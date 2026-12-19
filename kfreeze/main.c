/* kfreeze v1 (15/12/2026): a coloured screen while a game starts.
 * Measured with v0: after VitaXMB's last frame nothing is posted for ~8-10 s, then the game streams at 60 fps.
 * v1: VitaXMB creates ux0:data/kfreeze/go right before it asks the system for a game. This module then
 *  - allocates its own 960x544 picture in video memory and fills it (a PSP-like blue gradient),
 *  - posts it on index 0 of both display heads every ~16 ms,
 *  - keeps every other process's index-0 post off the screen (pass-through for index 1 and for everything else),
 *  - ends when a process other than VitaXMB has posted STREAM frames (the game runs), when VitaXMB posts STREAM
 *    frames again (the launch failed), or after MAX_MS; then the next post of the app shows as usual.
 * Safety:
 *  - module_start only starts a thread; nothing is hooked during boot.
 *  - the hook is installed 20 s after start, and only if ux0:data/kfreeze/on exists (delete it = off).
 *  - ux0:data/kfreeze/pending exists during the hook's first 60 s and during every window; found at start = the last
 *    try died: "on" is deleted and nothing is hooked.
 *  - ux0:data/kfreeze/active exists while the hook is installed: VitaXMB and NoLiveArea then leave the panel on. */
#include <psp2kern/types.h>
#include <psp2kern/display.h>
#include <psp2kern/io/fcntl.h>
#include <psp2kern/io/stat.h>
#include <psp2kern/io/dirent.h>
#include <psp2kern/kernel/modulemgr.h>
#include <psp2kern/kernel/threadmgr.h>
#include <psp2kern/kernel/sysmem.h>
#include <psp2kern/kernel/suspend.h>
#include <psp2kern/ctrl.h>
#include <taihen.h>
#include <psp2kern/kernel/utils.h>
#include <psp2kern/kernel/sysroot.h>
#include <psp2kern/kernel/sysclib.h>
#include <psp2kern/kernel/threadmgr/thread.h>

#define DIR      "ux0:data/kfreeze"
#define F_ON     DIR "/on"
#define F_PEND   DIR "/pending"
#define F_STRIKE DIR "/strike"
#define F_LOG    DIR "/log.txt"
#define F_GO     DIR "/go"
#define F_PIC    DIR "/pic.raw"   /* 960x544 R G B A, written once by VitaXMB (the end picture of the PSP boot movie) */
#define F_ACTIVE DIR "/active"
#define F_HOLD1  DIR "/hold1"   /* also keep non-null index-1 posts off screen during a window (NULL ones always pass) */
#define STREAM   12
#define MAX_MS   20000
#define W 960
#define H 544

static tai_hook_ref_t sfb_ref, so_ref;
static SceUID so_h = -1;
static volatile int so_want[2][2], so_held;
static SceUID sfb_h = -1, th = -1;
static volatile int run = 1;

static volatile int win;                 /* a window is open */
static volatile int hp_mode3, hp_state = -1;   /* the Home panel (declared early: the display hook reads them) */
static volatile unsigned xmb_pid, last0_pid, other_pid, other_n, xmb_n, swallowed, calls;
static volatile int hold1;
static volatile int adn_on;   /* the boot animation is on screen */
static unsigned shell1;
#define NP1 6
static volatile unsigned p1_pid[NP1], p1_null[NP1], p1_set[NP1];
static unsigned *fb; static SceUID fb_uid = -1;
static volatile unsigned mute_n, mute_len, mute_freq, mute_mode, mute_off;
/* 16/12: a game may have its own picture, ux0:data/kfreeze/pic-<TITLEID>.raw (same format), read at hook time too */
#define NGP 4
static char gp_id[NGP][16]; static unsigned *gp_fb[NGP]; static int ngp;

static unsigned ms(void) { return (unsigned)(ksceKernelGetSystemTimeWide() / 1000); }

/* 18/12 v8: the hand-over is done inside VitaXMB's own post: owners go back and that very frame is shown at once.
 * Before, owners went back from our thread and the screen had no frame of VitaXMB's until its next post: one black frame. */
static volatile int ho_req, ho_done, ho_res;
static int give_owners(void) {
  adn_on = 0; win = 0; hold1 = 0;
  for (int hh = 0; hh < 2; hh++) TAI_CONTINUE(int, sfb_ref, hh, 1, NULL, 0);
  int a = 0;
  for (int hh = 0; hh < 2; hh++) {
    int w0 = so_want[hh][0] != -1 ? so_want[hh][0] : (int)other_pid;
    if (w0 > 0) a |= TAI_CONTINUE(int, so_ref, hh, 0, w0); else TAI_CONTINUE(int, sfb_ref, hh, 0, NULL, 0);
    int w1 = so_want[hh][1] != -1 ? so_want[hh][1] : (int)xmb_pid;
    if (w1 > 0) a |= TAI_CONTINUE(int, so_ref, hh, 1, w1);
  }
  return a;
}
/* 18/12 v10 diagnosis: every post that reaches the screen while the boot animation plays (pid, head, index, picture or NULL, ms) */
#define PL_N 48
static volatile unsigned pl_n, pl_t[PL_N], pl_pid[PL_N], pl_hi[PL_N];
static int sfb_pass(int head, int index, const SceDisplayFrameBuf *p, int sync, unsigned pid) {
  if (adn_on) { unsigned i = pl_n++; if (i < PL_N) { pl_t[i] = ms(); pl_pid[i] = pid; pl_hi[i] = (unsigned)head << 8 | (unsigned)index << 4 | (p && p->base ? 1 : 0); } }
  return TAI_CONTINUE(int, sfb_ref, head, index, p, sync);
}
static int sfb_p(int head, int index, const SceDisplayFrameBuf *p, int sync) {
  calls++;
  unsigned pid = (unsigned)ksceKernelGetProcessId();
  if (win && index == 1) {                              /* index 1 during a window: who posts there, NULL or a picture */
    int i; for (i = 0; i < NP1; i++) if (p1_pid[i] == pid || !p1_pid[i]) break;
    if (i < NP1) { p1_pid[i] = pid; if (p && p->base) p1_set[i]++; else p1_null[i]++; }
    if (hold1 && p && p->base) { swallowed++; return 0; }
  }
  if (ho_req && !ho_done && win && head == 0 && index == 0 && p && p->base && pid == other_pid) {
    ho_res = give_owners(); ho_done = 1;
    return TAI_CONTINUE(int, sfb_ref, head, index, p, sync);
  }
  if (index == 0 && p && p->base) {
    if (!win) last0_pid = pid;
    else if (pid != 0x10005) {                          /* (our own posts go straight to the original, never through here) */
      if (hp_mode3 && hp_state >= 0 && hp_state != 3 && pid == xmb_pid) { if (head == 0) xmb_n++; return sfb_pass(head, index, p, sync, pid); }
      if (head == 0) {
        if (pid == xmb_pid) xmb_n++;
        else { if (pid != other_pid) { other_pid = pid; other_n = 0; } other_n++; }
      }
      swallowed++;
      return 0;
    }
  }
  return sfb_pass(head, index, p, sync, pid);
}

static int so_p(int head, int index, SceUID pid) {
  if (win && head >= 0 && head < 2 && index >= 0 && index < 2) { so_want[head][index] = pid; so_held++; return 0; }
  return TAI_CONTINUE(int, so_ref, head, index, pid);
}
static int put_hex(char *o, unsigned v) { for (int i = 0; i < 8; i++) o[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; return 8; }
static int put_s(char *o, const char *s) { int n = 0; while (s[n]) { o[n] = s[n]; n++; } return n; }
static void log_line(const char *s) {
  SceUID f = ksceIoOpen(F_LOG, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
  if (f < 0) return;
  int n = 0; while (s[n]) n++;
  ksceIoWrite(f, s, n); ksceIoClose(f);
}
static void log_v(const char *s, unsigned v) { char b[120]; int n = put_s(b, s); n += put_hex(b + n, v); b[n++] = '\n'; b[n] = 0; log_line(b); }
static int exists(const char *p) { SceUID f = ksceIoOpen(p, SCE_O_RDONLY, 0); if (f < 0) return 0; ksceIoClose(f); return 1; }
static void touch(const char *p) { SceUID f = ksceIoOpen(p, SCE_O_WRONLY | SCE_O_CREAT, 0777); if (f >= 0) ksceIoClose(f); }

/* the picture: a soft vertical gradient, deep PSP blue at the top to a lighter blue at the bottom (A B G R) */
static void draw(void) {
  for (int y = 0; y < H; y++) {
    unsigned r = 0x10 + (y * 0x30) / H, g = 0x30 + (y * 0x50) / H, b = 0x80 + (y * 0x60) / H;
    unsigned c = 0xFF000000u | (b << 16) | (g << 8) | r;
    unsigned *row = fb + y * W;
    for (int x = 0; x < W; x++) row[x] = c;
  }
}

/* allocated once and kept (the panel may still show it after a window); the picture is read here, never during a launch */
static int prepare(void) {
  if (fb_uid >= 0) return 0;
  fb_uid = ksceKernelAllocMemBlock("kfreeze_fb", 0x40408006 /* KERNEL_CDRAM_RW */, 0x200000, NULL);
  if (fb_uid < 0) { log_v("cdram alloc failed ", (unsigned)fb_uid); fb_uid = ksceKernelAllocMemBlock("kfreeze_fb", 0x30808006 /* KERNEL_ROOT_PHYCONT_NC_RW */, 0x200000, NULL); }
  if (fb_uid < 0) { log_v("alloc failed ", (unsigned)fb_uid); return -1; }
  void *b0 = 0; ksceKernelGetMemBlockBase(fb_uid, &b0); fb = b0;
  int got = 0;
  SceUID f = ksceIoOpen(F_PIC, SCE_O_RDONLY, 0);
  if (f >= 0) { got = ksceIoRead(f, fb, W * H * 4); ksceIoClose(f); }
  if (got == W * H * 4) log_line("picture: the PSP boot movie end (pic.raw)\n");
  else { draw(); log_v("picture: blue gradient (pic.raw read ", (unsigned)got); }
  SceUID d = ksceIoDopen(DIR);
  if (d >= 0) {
    SceIoDirent e;
    while (ngp < NGP && ksceIoDread(d, &e) > 0) {
      const char *n = e.d_name; int l = 0; while (n[l]) l++;
      if (l < 9 || l > 4 + 15 + 4 || n[0] != 'p' || n[1] != 'i' || n[2] != 'c' || n[3] != '-' || n[l-4] != '.' || n[l-3] != 'r') continue;
      SceUID u = ksceKernelAllocMemBlock("kfreeze_gp", 0x40408006, 0x200000, NULL);
      if (u < 0) u = ksceKernelAllocMemBlock("kfreeze_gp", 0x30808006, 0x200000, NULL);
      if (u < 0) { log_v("game picture alloc failed ", (unsigned)u); break; }
      void *b = 0; ksceKernelGetMemBlockBase(u, &b);
      char path[64]; int k = put_s(path, DIR "/"); for (int i = 0; i < l; i++) path[k++] = n[i]; path[k] = 0;
      int g2 = 0; SceUID f2 = ksceIoOpen(path, SCE_O_RDONLY, 0);
      if (f2 >= 0) { g2 = ksceIoRead(f2, b, W * H * 4); ksceIoClose(f2); }
      if (g2 != W * H * 4) { ksceKernelFreeMemBlock(u); log_line("game picture unreadable: "); log_line(path); log_line("\n"); continue; }
      int j; for (j = 0; j < l - 8 && j < 15; j++) gp_id[ngp][j] = n[4 + j]; gp_id[ngp][j] = 0;
      gp_fb[ngp++] = b;
      log_line("game picture: "); log_line(gp_id[ngp - 1]); log_line("\n");
    }
    ksceIoDclose(d);
  }
  return 0;
}

static void window(const char *tid) {
  unsigned t0 = ms();
  if (fb_uid < 0 && prepare() < 0) return;
  void *base = fb; int gp = -1;
  for (int i = 0; i < ngp; i++) {
    int j = 0; while (gp_id[i][j] && gp_id[i][j] == tid[j]) j++;
    if (!gp_id[i][j] && !tid[j]) { base = gp_fb[i]; gp = i; break; }
  }
  SceDisplayFrameBuf f = { sizeof(SceDisplayFrameBuf), base, W, 0 /* A8B8G8R8 */, W, H };
  for (int hd = 0; hd < 2; hd++) for (int ix = 0; ix < 2; ix++) so_want[hd][ix] = -1;
  so_held = 0;
  xmb_pid = last0_pid; other_pid = 0; other_n = 0; xmb_n = 0; swallowed = 0;
  for (int i = 0; i < NP1; i++) p1_pid[i] = p1_null[i] = p1_set[i] = 0;
  hold1 = exists(F_HOLD1);
  win = 1;
  SceDisplayFrameBufInfo o1; o1.size = sizeof(o1);
  int ro = ksceDisplayGetProcFrameBufInternal(-1, 0, 1, &o1);
  shell1 = ro >= 0 ? (unsigned)o1.pid : 0;
  unsigned me = (unsigned)ksceKernelGetProcessId();
  for (int hd = 0; hd < 2; hd++) for (int ix = 0; ix < 2; ix++) TAI_CONTINUE(int, sfb_ref, hd, ix, &f, 0);
  int so = 0; for (int hd = 0; hd < 2; hd++) for (int ix = 0; ix < 2; ix++) so |= TAI_CONTINUE(int, so_ref, hd, ix, me);
  int r0 = TAI_CONTINUE(int, sfb_ref, 0, 0, &f, 1), r1 = TAI_CONTINUE(int, sfb_ref, 0, 1, &f, 1);
  TAI_CONTINUE(int, sfb_ref, 1, 0, &f, 1); TAI_CONTINUE(int, sfb_ref, 1, 1, &f, 1);
  unsigned t_post = ms() - t0;                          /* on screen first; the card is touched only after (it can take 0.5-1 s) */
  touch(F_PEND);
  if (gp >= 0) { log_line("  picture of "); log_line(tid); log_line("\n"); }
  log_v("  index 1 before: result ", (unsigned)ro); log_v("    owner pid ", shell1);
  log_v("  set owner to us (0 = ok) ", (unsigned)so);
  log_v("window open, VitaXMB pid ", xmb_pid); log_v("  first post head0 ", (unsigned)r0); log_v("  first post index 1 ", (unsigned)r1);
  log_v("  ms to first post ", t_post); log_v("  hold index 1 ", (unsigned)hold1);
  const char *why = "timeout";
  if (r0 < 0) { why = "first post refused"; goto close; }
  int checked = 0; unsigned last = ms();
  while (run) {
    ksceKernelDelayThread(16000);
    if (other_n >= STREAM) { why = "game streams"; break; }
    if (xmb_n >= STREAM) { why = "VitaXMB posts again"; break; }
    { unsigned sh = 0; for (int i = 0; i < NP1; i++) if (p1_pid[i] == shell1) sh = p1_set[i];
      if (sh >= 240 && !so_held) { why = "the shell draws a lot (a dialog?), screen given back"; break; } }   /* 16/12: a "close VitaXMB?" dialog stayed hidden 20 s (2370 shell pictures; a normal launch ~140) */
    if (ms() - t0 > MAX_MS) break;
    if (!checked && ms() - t0 > 1000) {
      checked = 1;
      for (int ix = 0; ix < 2; ix++) {
        SceDisplayFrameBufInfo inf; inf.size = sizeof(inf);
        int r = ksceDisplayGetProcFrameBufInternal(-1, 0, ix, &inf);
        log_v(ix ? "  at 1 s, index 1 result " : "  at 1 s, index 0 result ", (unsigned)r);
        if (r >= 0) { log_v("    pid ", (unsigned)inf.pid); log_v("    base ", (unsigned)inf.framebuf.base); log_v("    ours ", (unsigned)(inf.framebuf.base == base)); }
      }
    }
    if (ms() - last >= 100) { last = ms(); for (int hd = 0; hd < 2; hd++) for (int ix = 0; ix < 2; ix++) TAI_CONTINUE(int, sfb_ref, hd, ix, &f, 1); }
  }
close:
  win = 0;
  for (int hd = 0; hd < 2; hd++) TAI_CONTINUE(int, sfb_ref, hd, 1, NULL, 0);     /* our layer 1 off before it goes back */
  { int a = 0;
    for (int hd = 0; hd < 2; hd++) {
      int w0 = so_want[hd][0] != -1 ? so_want[hd][0] : (int)other_pid;                          /* index 0: what the system asked, else the game */
      if (w0 > 0) a |= TAI_CONTINUE(int, so_ref, hd, 0, w0); else TAI_CONTINUE(int, sfb_ref, hd, 0, NULL, 0);
      int w1 = so_want[hd][1] != -1 ? so_want[hd][1] : (int)shell1;                              /* index 1: what the system asked, else the shell */
      if (w1 > 0) a |= TAI_CONTINUE(int, so_ref, hd, 1, w1);
    }
    log_v("  owner changes held during the window ", so_held); log_v("    asked for index 0 ", (unsigned)so_want[0][0]); log_v("    asked for index 1 ", (unsigned)so_want[0][1]);
    log_v("  owners given back (0 = ok) ", (unsigned)a); }
  log_line("window closed: "); log_line(why); log_line("\n");
  log_v("  ms open ", ms() - t0);
  log_v("  shell sound buffers made silent ", mute_n); log_v("    len ", mute_len); log_v("    freq ", mute_freq); log_v("    mode ", mute_mode); mute_n = 0; log_v("  game pid ", other_pid); log_v("  posts kept off screen ", swallowed);
  for (int i = 0; i < NP1 && p1_pid[i]; i++) { log_v("  index 1 pid ", p1_pid[i]); log_v("    pictures ", p1_set[i]); log_v("    NULL ", p1_null[i]); }
  ksceIoRemove(F_PEND);
}


/* 16/12: the Vita's own start sound plays over the PSP jingle. Probe: who sends sound (process, port) and when;
 * the user syscall sceAudioOutOutput is hooked at its kernel export, so every process counts. Logged once a second. */
static tai_hook_ref_t ao_ref, aop_ref; static SceUID ao_h = -1, aop_h = -1;
#define NAO 12
static volatile unsigned ao_pid[NAO], ao_port[NAO], ao_n[NAO], ao_done[NAO];
static volatile int aop_type[8], aop_r[8]; static volatile unsigned aop_pid[8], aop_ms[8], aop_n;
int module_get_export_func(SceUID pid, const char *modname, uint32_t libnid, uint32_t funcnid, uintptr_t *func);
static int (*ao_getcfg)(int port, int type);
static const unsigned char zeros[1024];
static volatile unsigned new_pid[16]; static volatile int new_port[16];   /* ports opened after we hooked (+1): never the shell's start sound (its port is opened at boot); the plugin's jingle is one */
static int is_new_port(unsigned pid, int port) { for (int i = 0; i < 16 && new_port[i]; i++) if (new_port[i] == port + 1 && new_pid[i] == pid) return 1; return 0; }   /* 16/12: by pid too, a port number is per process (another app opened its own 7 and let the shell sound through) */
static int ao_p(int port, const void *buf) {
  unsigned pid = (unsigned)ksceKernelGetProcessId();
  /* during a launch window the shell's own start sound (its port heard it over the PSP jingle) is played silent */
  if (win && pid == shell1 && buf && !mute_off && !is_new_port(pid, port)) {        /* 16/12: writing zeros into its buffer (+ GetConfig) brought a "close VitaXMB?" dialog */
    mute_n++;                                           /* the buffer is not sent; the call takes the time it would have (1024 samples at 48 kHz, measured) */
    ksceKernelDelayThread(21333);
    return 0;
  }
  for (int i = 0; i < NAO; i++) {
    if (!ao_n[i] && !ao_pid[i]) { ao_pid[i] = pid; ao_port[i] = (unsigned)port; }
    if (ao_pid[i] == pid && ao_port[i] == (unsigned)port) { ao_n[i]++; break; }
  }
  return TAI_CONTINUE(int, ao_ref, port, buf);
}
static int aop_p(int type, int len, int freq, int mode) {
  int r = TAI_CONTINUE(int, aop_ref, type, len, freq, mode);
  if (r >= 0) { unsigned me = (unsigned)ksceKernelGetProcessId(); int i; for (i = 0; i < 16 && !(new_port[i] == r + 1 && new_pid[i] == me); i++) if (!new_port[i]) { new_pid[i] = me; new_port[i] = r + 1; break; } }
  unsigned k = aop_n++; if (k < 8) { aop_type[k] = type; aop_r[k] = r; aop_pid[k] = (unsigned)ksceKernelGetProcessId(); aop_ms[k] = ms(); }
  return r;
}
static void ao_flush(void) {
  static unsigned at, opened; if (ms() - at < 1000) return; at = ms();
  while (opened < aop_n && opened < 8) { log_v("audio port opened by pid ", aop_pid[opened]); log_v("  type ", (unsigned)aop_type[opened]); log_v("  port ", (unsigned)aop_r[opened]); log_v("  at ms ", aop_ms[opened]); opened++; }
  for (int i = 0; i < NAO && ao_pid[i]; i++) if (ao_n[i] != ao_done[i]) {
    log_v("sound pid ", ao_pid[i]); log_v("  port ", ao_port[i]); log_v("  buffers ", ao_n[i] - ao_done[i]); log_v("  at ms ", at); ao_done[i] = ao_n[i]; }
}

/* ---- Home panel (16/12): Home in a game shows a PSP-like "Quit the game?" panel instead of the Vita menu.
 * NoLiveArea (in the shell) decides: it calls kfreezeHome() (a syscall exported here) and reads the buttons itself.
 * This module only shows the panel: the game's picture (pic-<TITLEID>.raw, else pic.raw) with a band blended in the
 * middle (home-no.raw / home-yes.raw: 960 x HB, R G B A, read at hook time). States: 1 = open, cursor on "No";
 * 2 = cursor on "Yes"; 3 = "Yes" chosen: plain picture until the next app (VitaXMB) streams; 0 = "No" chosen: shown
 * until the game streams again (at most 4 s). Off: delete ux0:data/kfreeze/home (checked by NoLiveArea). */
#include <psp2kern/kernel/cpu.h>
#include <psp2kern/kernel/sysmem/data_transfers.h>
#define HB 170
#define HY ((H - HB) / 2)
static unsigned *hp_band[2];            /* 0 = cursor on No, 1 = cursor on Yes */
static unsigned *hp_comp, *hp_comp2, *hp_copy; static SceUID hp_uid = -1;   /* 17/12 v3: hp_comp/hp_comp2 = the No/Yes band on a transparent page (index 1), hp_copy = the game frame kept for Yes */   /* 17/12: one composed picture per answer, the cursor only switches */
static volatile unsigned hp_game_pid;
static volatile int hp_req = -1; static char hp_tid[16];

static void hp_load(void) {
  SceUID u = ksceKernelAllocMemBlock("kfreeze_hp", 0x40408006, 0x600000, NULL);
  if (u < 0) u = ksceKernelAllocMemBlock("kfreeze_hp", 0x30808006, 0x600000, NULL);
  if (u < 0) { log_v("home panel alloc failed ", (unsigned)u); return; }
  void *b = 0; ksceKernelGetMemBlockBase(u, &b);
  unsigned *bands = (unsigned *)b;           /* read into the copy buffer first, the overlays are built from them */
  const char *nm[2] = { DIR "/home-no.raw", DIR "/home-yes.raw" };
  for (int i = 0; i < 2; i++) {
    int got = 0; SceUID f = ksceIoOpen(nm[i], SCE_O_RDONLY, 0);
    if (f >= 0) { got = ksceIoRead(f, bands + i * W * HB, W * HB * 4); ksceIoClose(f); }
    if (got != W * HB * 4) { log_line("home panel picture unreadable\n"); ksceKernelFreeMemBlock(u); return; }
  }
  hp_copy = b; hp_comp = (unsigned *)b + 0x80000; hp_comp2 = (unsigned *)b + 0x100000;
  for (int k = 0; k < 2; k++) { unsigned *o = k ? hp_comp2 : hp_comp, *bd = bands + k * W * HB;
    for (int i = 0; i < W * H; i++) o[i] = 0;                     /* transparent: the game shows through */
    for (int i = 0; i < W * HB; i++) o[W * HY + i] = bd[i]; }
  hp_mode3 = 1; hp_band[0] = bands; hp_band[1] = bands + W * HB; hp_uid = u;
  log_line("home panel ready\n");
}
static unsigned *hp_base(void) {
  for (int i = 0; i < ngp; i++) { int j = 0; while (gp_id[i][j] && gp_id[i][j] == hp_tid[j]) j++; if (!gp_id[i][j] && !hp_tid[j]) return gp_fb[i]; }
  return fb;
}
static char hp_ctid[2][16]; static int hp_cok[2];      /* 17/12: what hp_comp holds; composed ahead when a game comes to the front, so Home shows it at once */
static unsigned hp_pre_at; static volatile int hp_pre; static volatile unsigned hp_kopen, hp_seen; static char hp_pre_tid[16];
static unsigned *hp_comp_no(void) { return hp_comp; }
static int hp_composed(int yes) { if (!hp_cok[yes]) return 0; for (int i = 0; i < 16; i++) { if (hp_ctid[yes][i] != hp_tid[i]) return 0; if (!hp_tid[i]) break; } return 1; }
static void hp_compose(int yes) {
  unsigned *src = hp_base(), *band = hp_band[yes ? 1 : 0], *hp_comp = yes ? hp_comp2 : hp_comp_no();
  for (int i = 0; i < W * HY; i++) hp_comp[i] = src[i];
  for (int i = W * (HY + HB); i < W * H; i++) hp_comp[i] = src[i];
  for (int i = 0; i < W * HB; i++) {
    unsigned p = band[i], s = src[W * HY + i], a = p >> 24, na = 255 - a, o = 0xFF000000u;
    for (int sh = 0; sh < 24; sh += 8) { unsigned v = ((p >> sh) & 255) * a + ((s >> sh) & 255) * na + 128; o |= ((v + (v >> 8)) >> 8) << sh; }   /* /255 without a division */
    hp_comp[W * HY + i] = o;
  }
  for (int i = 0; i < 16; i++) hp_ctid[yes][i] = hp_tid[i]; hp_cok[yes] = 1;
}
/* 16/12 night: the shell no longer tells its plugin about Home (no event 8, no PS bit in its pad reads):
 * the kernel reads the pad itself every 10 ms and counts PS (Home) presses; NoLiveArea asks with kfreezeHome(9). */
/* 17/12: a LONG press on Home must open the Vita's quick menu only, not the panel: a press counts when the
 * button is let go within 500 ms (the panel then shows at the release). */
static volatile unsigned home_presses, ps_last_ms, ps_all, ps_long; static int ps_long_done; static int ps_was; static unsigned ps_down_at;
static void ps_poll(void) {
  SceCtrlData c; c.buttons = 0;
  if (ksceCtrlPeekBufferPositive(0, &c, 1) < 0) return;
  int d = (c.buttons & SCE_CTRL_PSBUTTON) != 0;
  /* 17/12 v2: the panel opens AT the press (the shell then pauses the game, as on 16/12); a press still held after
   * 500 ms is a long press: NoLiveArea closes the panel at once and the shell shows its quick menu. */
  if (d && !ps_was) { ps_down_at = ms(); home_presses++; ps_long_done = 0; }
  if (d && ps_was && !ps_long_done && ms() - ps_down_at >= 500) { ps_long_done = 1; ps_long++; }
  if (!d && ps_was) { ps_last_ms = ms() - ps_down_at; ps_all++; }
  ps_was = d;
}
int kfreezeHome(int state, const char *tid) {
  uint32_t st; ENTER_SYSCALL(st);
  int r = -1;
  if (state == 9) r = (int)(home_presses & 0x7fffffff);
  else if (state == 10) r = (int)((ps_all << 16) | (ps_last_ms & 0xffff));
  else if (state == 11) r = (int)(ps_long & 0x7fffffff);
  else if (state == 12) r = hp_state;
  else if (state == 16) r = (int)(xmb_pid & 0x7fffffff);   /* the game the panel is over (its pid) */
  else if (state == 14) r = ps_was;
  else if (state == 13 && tid) { char t[16]; for (int i = 0; i < 16; i++) t[i] = hp_tid[i]; t[15] = 0; r = t[0] ? (ksceKernelMemcpyKernelToUser((void *)tid, t, 16) < 0 ? -2 : 0) : -3; }
  else if (sfb_h >= 0 && hp_uid >= 0) {
    if (state == 6 && tid) { char t[16] = {0}; ksceKernelStrncpyFromUser(t, tid, 15); t[15] = 0; for (int i = 0; i < 16; i++) hp_pre_tid[i] = t[i]; hp_pre = 1; EXIT_SYSCALL(st); return 0; }
    if (state == 1 && tid) { char t[16] = {0}; ksceKernelStrncpyFromUser(t, tid, 15); t[15] = 0; for (int i = 0; i < 16; i++) hp_tid[i] = t[i]; }
    hp_req = state; r = 0;
  }
  EXIT_SYSCALL(st);
  return r;
}

static void home_window(void) {
  /* 17/12 v3: the game stays on screen, paused (index 0 untouched), the "Quit the game?" band is posted on
   * index 1 (the shell layer, drawn over the game) on a transparent page. Yes: the game frame is copied first, then
   * shown on index 0 until VitaXMB draws (the game's memory goes away with it). */
  unsigned t0 = ms();
  if (fb_uid < 0 && prepare() < 0) return;
  hp_state = 1; hp_req = -1;
  for (int hd = 0; hd < 2; hd++) for (int ix = 0; ix < 2; ix++) so_want[hd][ix] = -1;
  so_held = 0;
  SceDisplayFrameBufInfo o0; o0.size = sizeof(o0);
  int g0 = ksceDisplayGetProcFrameBufInternal(-1, 0, 0, &o0);
  unsigned game = g0 >= 0 ? (unsigned)o0.pid : 0;
  xmb_pid = game; other_pid = 0; other_n = 0; xmb_n = 0; swallowed = 0;
  for (int i = 0; i < NP1; i++) p1_pid[i] = p1_null[i] = p1_set[i] = 0;
  hold1 = 1;
  win = 1;
  SceDisplayFrameBufInfo o1; o1.size = sizeof(o1);
  shell1 = ksceDisplayGetProcFrameBufInternal(-1, 0, 1, &o1) >= 0 ? (unsigned)o1.pid : 0;
  unsigned me = (unsigned)ksceKernelGetProcessId();
  SceDisplayFrameBuf ov = { sizeof(SceDisplayFrameBuf), hp_comp, W, 0, W, H };
  for (int hd = 0; hd < 2; hd++) { TAI_CONTINUE(int, sfb_ref, hd, 1, &ov, 0); TAI_CONTINUE(int, so_ref, hd, 1, me); TAI_CONTINUE(int, sfb_ref, hd, 1, &ov, 1); }
  log_v("home panel open (v3), ms to first post ", ms() - t0); log_v("  game pid ", game); log_v("  shell pid ", shell1);
  if (g0 >= 0) { log_v("  game frame w ", o0.framebuf.width); log_v("    pitch ", o0.framebuf.pitch); log_v("    format ", o0.framebuf.pixelformat); }
  const char *why = "timeout (60 s)"; unsigned last = ms(), t_end = 0;
  SceDisplayFrameBuf cp = { sizeof(SceDisplayFrameBuf), hp_copy, W, 0, W, H };
  while (run) {
    ksceKernelDelayThread(10000);
    ps_poll();
    int q = hp_req; if (q >= 0) { hp_req = -1;
      if (q == 1 || q == 2) { if (hp_state == 1 || hp_state == 2) { hp_state = q; ov.base = q == 2 ? hp_comp2 : hp_comp; for (int hd = 0; hd < 2; hd++) TAI_CONTINUE(int, sfb_ref, hd, 1, &ov, 1); } }
      else if (q == 3) {
        int ok = -1;
        if (0 && g0 >= 0 && o0.framebuf.base && o0.framebuf.pitch <= W && o0.framebuf.height <= H) {   /* 17/12: the copy reads black (game frame not readable this way): the launch picture instead */
          unsigned len = o0.framebuf.pitch * o0.framebuf.height * 4;
          ok = ksceKernelCopyFromUserProc(game, hp_copy, (const void *)o0.framebuf.base, len);
          cp.pitch = o0.framebuf.pitch; cp.width = o0.framebuf.width; cp.height = o0.framebuf.height; cp.pixelformat = o0.framebuf.pixelformat;
        }
        if (ok < 0) { cp.base = hp_base(); cp.pitch = W; cp.width = W; cp.height = H; cp.pixelformat = 0; }
        log_v("  home: yes, game frame copied (0 = ok) ", (unsigned)ok);
        for (int hd = 0; hd < 2; hd++) { TAI_CONTINUE(int, sfb_ref, hd, 0, &cp, 0); TAI_CONTINUE(int, so_ref, hd, 0, me); TAI_CONTINUE(int, sfb_ref, hd, 0, &cp, 1); }
        for (int hd = 0; hd < 2; hd++) TAI_CONTINUE(int, sfb_ref, hd, 1, NULL, 0);
        hp_state = 3; t_end = ms(); other_n = 0; }
      else if (q == 4) { why = "yes: VitaXMB has drawn (told by NoLiveArea)"; hp_state = 3; break; }
      else if (q == 5) { why = "long press: the Vita quick menu"; break; }
      else if (q == 7) { if (hp_state == 0) { hp_state = 5; t_end = ms(); for (int hd = 0; hd < 2; hd++) TAI_CONTINUE(int, sfb_ref, hd, 1, NULL, 0); log_line("  home: game in front, band off\n"); } }
      else if (q == 0) { hp_state = 0; t_end = ms(); xmb_n = 0; log_line("  home: no\n"); }
      last = 0; }
    if (hp_state == 3 && other_n >= STREAM) { why = "yes: the next app streams"; break; }
    if (hp_state == 3 && ms() - t_end > MAX_MS) { why = "yes: timeout"; break; }
    if (hp_state == 0 && ms() - t_end > 1500) { why = "no: 1.5 s"; break; }
    if (hp_state == 5 && ms() - t_end > 700) { why = "no: the game is in front, shell layer held 700 ms"; break; }
    if ((hp_state == 1 || hp_state == 2) && ms() - t0 > 60000) break;
    if ((hp_state == 1 || hp_state == 2) && ms() - last >= 100) { last = ms(); for (int hd = 0; hd < 2; hd++) TAI_CONTINUE(int, sfb_ref, hd, 1, &ov, 1); }
    if (hp_state == 3 && ms() - last >= 100) { last = ms(); for (int hd = 0; hd < 2; hd++) TAI_CONTINUE(int, sfb_ref, hd, 0, &cp, 1); }
  }
  win = 0; hp_seen = home_presses;                     /* the Home press that answered No must not open the panel again */
  for (int hd = 0; hd < 2; hd++) TAI_CONTINUE(int, sfb_ref, hd, 1, NULL, 0);
  { int a = 0;
    for (int hd = 0; hd < 2; hd++) {
      if (hp_state == 3) { int w0 = other_pid ? (int)other_pid : so_want[hd][0];   /* 17/12: Yes = VitaXMB in front, never what the shell asked during the panel (its LiveArea and hint came up) */ if (w0 > 0) a |= TAI_CONTINUE(int, so_ref, hd, 0, w0); else TAI_CONTINUE(int, sfb_ref, hd, 0, NULL, 0); }
      else if (so_want[hd][0] != -1 && so_want[hd][0] != (int)game) { /* the system asked index 0 for someone else while paused: the game keeps it (it runs again) */ }
      int w1 = so_want[hd][1] != -1 ? so_want[hd][1] : (int)shell1;
      if (w1 > 0) a |= TAI_CONTINUE(int, so_ref, hd, 1, w1);
    }
    log_v("  owners given back (0 = ok) ", (unsigned)a); }
  log_v("  other pid ", other_pid); log_v("    its posts ", other_n); log_v("  game posts ", xmb_n); log_v("  owner changes held ", so_held);
  log_v("    asked index 0 ", (unsigned)so_want[0][0]); log_v("    asked index 1 ", (unsigned)so_want[0][1]);
  hp_state = -1;
  log_line("home panel closed: "); log_line(why); log_line("\n");
  log_v("  ms open ", ms() - t0); log_v("  shell sound buffers made silent ", mute_n); mute_n = 0;
}

/* 16/12 night: the Vita took > 6 s to shut down (PS light blinking), and vitacompanion's reboot then cut the power:
 * the memory card was left half closed twice. This thread opened ux0:data/kfreeze/go every 10 ms and wrote its log
 * every second. Now any power event (shutdown, reboot, sleep) stops all card access for 10 s (or until a resume). */
static volatile unsigned quiet_until, pw_events, pw_last;
static int pw_handler(int resume, int eventid, void *args, void *opt) {
  (void)args; (void)opt;
  pw_events++; pw_last = ((unsigned)resume << 16) | ((unsigned)eventid & 0xffff);
  quiet_until = resume ? 0 : ms() + 10000;
  return 0;
}

/* 18/12: the boot animation. ux0:data/kfreeze/adn (switch) + adn.bin (480 frames, 480x272 pitch 512 RGBA, raw deflate,
 * 30 fps). Played from module start until VitaXMB streams; the last frame is held. Same safety as a window: "pending" during
 * the whole play, so a hang there switches kfreeze off at the next start. Delete ux0:data/kfreeze/adn = off. */
#define F_ADN    DIR "/adn"
#define F_ADNBIN DIR "/adn.bin"
#define AW 480
#define AH 272
#define AP 512
#define ANMAX 600
#define RING  0x100000   /* 18/12 v3: a 1 MB ring kept full by small reads (v2 read 1 MB at once: ~110 ms stalls every 1.3 s) */
#define CH    0x8000     /* one small card read: 32 KB, a few ms */
#define FBSZ  (AP * AH * 4)
static unsigned adn_tab[ANMAX][2];
/* 18/12 v5: the card is read by its own thread, so a read never delays a frame */
static volatile unsigned rd_wr, rd_need, rd_stop, rd_n, rd_ms, rd_done = 1;
static unsigned rd_end; static SceUID rd_f; static char *rd_z;
static int adn_reader(SceSize a, void *b) {
  (void)a; (void)b;
  while (!rd_stop && rd_wr < rd_end) {
    unsigned w = rd_wr;
    if (w + CH > rd_need + RING) { ksceKernelDelayThread(2000); continue; }   /* ring full: the player has not caught up */
    unsigned rp = w % RING, c = CH; if (rp + c > RING) c = RING - rp; if (c > rd_end - w) c = rd_end - w;
    unsigned ti = ms();
    if (ksceIoLseek(rd_f, w, SCE_SEEK_SET) < 0) break;
    int got = ksceIoRead(rd_f, rd_z + rp, c); rd_n++; rd_ms += ms() - ti;
    if (got <= 0) break;
    __sync_synchronize();
    rd_wr = w + (unsigned)got;
  }
  __sync_synchronize(); rd_done = 1;
  return ksceKernelExitDeleteThread(0);
}
static void adn_boot(void) {
  unsigned t0 = ms();
  SceUID f = ksceIoOpen(F_ADNBIN, SCE_O_RDONLY, 0);
  if (f < 0) { log_v("adn: no adn.bin ", (unsigned)f); return; }
  unsigned char hd[16];
  if (ksceIoRead(f, hd, 16) != 16 || hd[0] != 'A' || hd[1] != 'D' || hd[2] != 'N' || hd[3] != '1') { ksceIoClose(f); log_line("adn: bad header\n"); return; }
  unsigned n = hd[12] | hd[13] << 8 | hd[14] << 16 | (unsigned)hd[15] << 24, fps = hd[10] | hd[11] << 8;
  if (!n || n > ANMAX || !fps || (hd[4] | hd[5] << 8) != AW || (hd[6] | hd[7] << 8) != AH || (hd[8] | hd[9] << 8) != AP) { ksceIoClose(f); log_v("adn: bad count ", n); return; }
  if (ksceIoRead(f, adn_tab, n * 8) != (int)(n * 8)) { ksceIoClose(f); log_line("adn: table\n"); return; }
  SceUID ub = ksceKernelAllocMemBlock("kfreeze_adn", 0x40408006, 0x200000, NULL);
  if (ub < 0) ub = ksceKernelAllocMemBlock("kfreeze_adn", 0x30808006, 0x200000, NULL);
  /* 18/12 v2: v1 inflated straight into the uncached video memory (every back-reference read from it): 149 of 480 frames,
   * all > 30 ms. Now the frame is inflated in cached memory and copied once into the video buffer. */
  SceUID uz = ksceKernelAllocMemBlock("kfreeze_adnz", 0x1020D006, RING + 0x20000, NULL);   /* + room to unwrap a frame that crosses the end */
  SceUID ud = ksceKernelAllocMemBlock("kfreeze_adnd", 0x1020D006, FBSZ, NULL);
  if (ub < 0 || uz < 0 || ud < 0) { log_v("adn: alloc ", (unsigned)ub); log_v("  ", (unsigned)uz); log_v("  ", (unsigned)ud);
    if (ub >= 0) ksceKernelFreeMemBlock(ub); if (uz >= 0) ksceKernelFreeMemBlock(uz); if (ud >= 0) ksceKernelFreeMemBlock(ud); ksceIoClose(f); return; }
  void *b0 = 0, *z = 0, *dec = 0; ksceKernelGetMemBlockBase(ub, &b0); ksceKernelGetMemBlockBase(uz, &z); ksceKernelGetMemBlockBase(ud, &dec);
  unsigned wr = adn_tab[0][0], fend = adn_tab[n - 1][0] + adn_tab[n - 1][1], io_n = 0, io_ms = 0, dec_ms = 0, dec_max = 0;
  int shown = -1, cur = 0; unsigned decoded = 0, slow = 0, last_post = 0;
  unsigned *buf[3] = { b0, (unsigned *)b0 + FBSZ / 4, (unsigned *)b0 + 2 * (FBSZ / 4) };   /* v11: three pictures in turn: the one written is never one a layer may still show */
  for (int i = 0; i < AP * AH; i++) buf[0][i] = buf[1][i] = buf[2][i] = 0xFF000000u;
  touch(F_PEND);
  sfb_h = taiHookFunctionExportForKernel(KERNEL_PID, &sfb_ref, "SceDisplay", 0x9FED47AC, 0x16466675, sfb_p);
  so_h = taiHookFunctionExportForKernel(KERNEL_PID, &so_ref, "SceDisplay", 0x9FED47AC, 0xB54962A1, so_p);
  log_v("adn: hooks ", (unsigned)sfb_h); log_v("  ", (unsigned)so_h);
  if (sfb_h < 0 || so_h < 0) goto out;
  for (int hh = 0; hh < 2; hh++) for (int ix = 0; ix < 2; ix++) so_want[hh][ix] = -1;
  so_held = 0; xmb_pid = 0; other_pid = 0; other_n = 0; xmb_n = 0; swallowed = 0; hold1 = 1;
  for (int i = 0; i < NP1; i++) p1_pid[i] = p1_pid[i] = p1_null[i] = p1_set[i] = 0;
  win = 1; adn_on = 1; pl_n = 0;
  unsigned me = (unsigned)ksceKernelGetProcessId();
  SceDisplayFrameBuf fr = { sizeof(SceDisplayFrameBuf), buf[0], AP, 0, AW, AH };
  for (int hh = 0; hh < 2; hh++) for (int ix = 0; ix < 2; ix++) TAI_CONTINUE(int, sfb_ref, hh, ix, &fr, 0);   /* posted first, then the owner (15/12) */
  int so = 0; for (int hh = 0; hh < 2; hh++) for (int ix = 0; ix < 2; ix++) so |= TAI_CONTINUE(int, so_ref, hh, ix, me);
  int r0 = TAI_CONTINUE(int, sfb_ref, 0, 0, &fr, 1);
  log_v("adn: owner to us ", (unsigned)so); log_v("adn: first post ", (unsigned)r0);
  const char *why = "timeout";
  if (r0 < 0) { why = "first post refused"; goto give; }
  for (int hh = 0; hh < 2; hh++) TAI_CONTINUE(int, sfb_ref, hh, 1, NULL, 0);   /* v12: index 1 off from the start, the animation on index 0 only: the shell turning index 1 off later (~11 s) no longer changes the layers (a flash) */
  rd_f = f; rd_z = z; rd_wr = wr; rd_end = fend; rd_need = wr; rd_stop = 0; rd_n = 0; rd_ms = 0; rd_done = 0;
  SceUID rth = ksceKernelCreateThread("kfreeze_adnrd", adn_reader, 0x40, 0x2000, 0, 0, NULL);
  if (rth < 0 || ksceKernelStartThread(rth, 0, NULL) < 0) { rd_done = 1; log_v("adn: reader ", (unsigned)rth); why = "no reader"; goto give; }
  ksceKernelChangeThreadPriority(ksceKernelGetThreadId(), 0x40);   /* 18/12 v4, smooth first (0xA0 starved the first seconds) */
  while (run) {
    int sp = ksceKernelSysrootGetShellPid(); if (sp > 0) xmb_pid = (unsigned)sp;   /* the shell's posts are held, never counted */
    if (other_n >= 8) { why = "VitaXMB posts"; break; }   /* v4: its first post can be black: a few frames in, it shows the menu */
    if (ms() - t0 > 40000) break;
    int idx = (int)((ms() - t0) * fps / 1000); if (idx >= (int)n) idx = n - 1;
    rd_need = adn_tab[idx][0];
    if (idx != shown && adn_tab[idx][0] + adn_tab[idx][1] > rd_wr) { ksceKernelDelayThread(1000); continue; }   /* not read yet: wait a moment */
    __sync_synchronize(); wr = rd_wr;
    if (idx != shown) {
      unsigned off = adn_tab[idx][0], sz = adn_tab[idx][1]; int nb = (cur + 1) % 3;
      if (sz <= 0x20000 && off + sz <= wr && off + RING >= wr) {
        unsigned td = ms(), rp = off % RING;
        if (rp + sz > RING) memcpy((char *)z + RING, z, rp + sz - RING);   /* the frame crosses the ring's end: its tail follows it */
        if (ksceDeflateDecompress(dec, FBSZ, (char *)z + rp, NULL) >= 0) { if (ms() - last_post < 20) ksceDisplayWaitVblankStart();   /* v9: buf[nb] was on screen until the vblank after the last post: never write into it before (one frame showed two moments mixed) */
          memcpy(buf[nb], dec, FBSZ); ksceKernelDcacheCleanRange(buf[nb], FBSZ);   /* v13: the picture is in memory before it is shown, never part of an older one still in the cache (a picture at the wrong moment) */ cur = nb; decoded++; }
        unsigned dd = ms() - td; dec_ms += dd; if (dd > dec_max) dec_max = dd; if (dd > 20) slow++;
      }
      shown = idx; fr.base = buf[cur];
      for (int hh = 0; hh < 2; hh++) for (int ix = 0; ix < 1; ix++) TAI_CONTINUE(int, sfb_ref, hh, ix, &fr, 1);
      last_post = ms();
    } else if (ms() - last_post >= 100) { for (int hh = 0; hh < 2; hh++) for (int ix = 0; ix < 1; ix++) TAI_CONTINUE(int, sfb_ref, hh, ix, &fr, 1); last_post = ms(); }
    { unsigned el = ms() - t0, nx = (unsigned)(idx + 1) * 1000 / fps;    /* sleep until the next frame is due */
      ksceKernelDelayThread(idx >= (int)n - 1 ? 8000 : nx > el + 1 ? (nx - el - 1) * 1000 : 1000); }
  }
give:
  rd_stop = 1; for (int w8 = 0; w8 < 1000 && !rd_done; w8++) ksceKernelDelayThread(1000);   /* the reader ends its read first (file and ring stay until then) */
  io_n = rd_n; io_ms = rd_ms;
  ksceKernelChangeThreadPriority(ksceKernelGetThreadId(), 0x40);
  { int a; ho_done = 0; ho_req = 1;
    for (int w = 0; w < 300 && !ho_done; w++) ksceKernelDelayThread(1000);   /* VitaXMB posts every ~16 ms: done in its next post */
    if (ho_done) { a = ho_res; log_line("adn: handed over in VitaXMB's own post\n"); }
    else { ho_done = 1; a = give_owners(); log_line("adn: handed over from here (no post within 300 ms)\n"); }
    ho_req = 0;
    log_v("adn: owners given back ", (unsigned)a); }
  log_line("adn: closed: "); log_line(why); log_line("\n");
  log_v("  ms played ", ms() - t0); log_v("  frames decoded ", decoded); log_v("  slow decodes (> 20 ms) ", slow); log_v("  last frame ", (unsigned)shown);
  log_v("  decode ms total ", dec_ms); log_v("  decode ms worst ", dec_max); log_v("  card reads ", io_n); log_v("  card ms ", io_ms);
  log_v("  VitaXMB pid ", other_pid); log_v("  shell pid ", xmb_pid); log_v("  held posts ", swallowed);
out:
  if (!rd_done) log_line("adn: reader still busy, ring kept\n"); else { ksceIoClose(f); ksceKernelFreeMemBlock(uz); }   /* never pull the ring from under a read */
  ksceKernelFreeMemBlock(ud);   /* the picture block stays: the screen may still show it for a moment */
  ksceIoRemove(F_PEND);
}
static int thread(SceSize a, void *b) {
  (void)a; (void)b;
  ksceIoRemove(F_ACTIVE);
  if (exists(F_PEND)) {                                   /* 18/12: one cut start (a forced power-off) is forgiven; two in a row switch off */
    ksceIoRemove(F_PEND);
    ksceIoRemove(F_STRIKE); log_line("pending found (cut start?): kept on. 18/12: never switched off by itself; holding L at power-on is the way out\n");
  }
  if (exists(F_ON) && exists(F_ADN) && !exists(F_PEND)) { log_line("-- kfreeze: boot animation\n"); log_v("system ms ", ms()); adn_boot(); }
  ksceKernelDelayThread(8 * 1000 * 1000);                /* 30 s of waiting was too long; still before VitaXMB's early launch */
  ksceIoMkdir(DIR, 0777);
  log_line("-- kfreeze v1 (coloured screen while a game starts)\n");
  log_v("system ms ", ms());
  if (exists(F_PEND)) {
    ksceIoRemove(F_PEND); ksceIoRemove(F_ON);
    log_line("pending found: the last hooked run died, switched off (on deleted)\n");
    return 0;
  }
  ksceIoRemove(F_GO);
  if (!exists(F_ON)) { log_line("no 'on' file: nothing hooked\n"); return 0; }
  touch(F_PEND);
  if (sfb_h < 0) sfb_h = taiHookFunctionExportForKernel(KERNEL_PID, &sfb_ref, "SceDisplay", 0x9FED47AC, 0x16466675, sfb_p);
  log_v("hook ksceDisplaySetFrameBufInternal ", (unsigned)sfb_h);
  if (sfb_h < 0) { ksceIoRemove(F_PEND); return 0; }
  if (so_h < 0) so_h = taiHookFunctionExportForKernel(KERNEL_PID, &so_ref, "SceDisplay", 0x9FED47AC, 0xB54962A1, so_p);
  log_v("hook ksceDisplaySetOwner ", (unsigned)so_h);
  if (so_h < 0) { taiHookReleaseForKernel(sfb_h, sfb_ref); sfb_h = -1; ksceIoRemove(F_PEND); return 0; }
  ao_h = taiHookFunctionExportForKernel(KERNEL_PID, &ao_ref, "SceAudio", TAI_ANY_LIBRARY, 0x02DB3F5F, ao_p);
  aop_h = taiHookFunctionExportForKernel(KERNEL_PID, &aop_ref, "SceAudio", TAI_ANY_LIBRARY, 0x5BC341E4, aop_p);
  { uintptr_t fn = 0; int r = module_get_export_func(KERNEL_PID, "SceAudio", 0x438BB957, 0x9C8EDAEA, &fn); if (r >= 0) ao_getcfg = (void *)fn; log_v("audio get config ", (unsigned)r); }
  mute_off = exists(DIR "/nomute");
  log_v("hook audio out ", (unsigned)ao_h); log_v("hook audio open ", (unsigned)aop_h);
  prepare();
  hp_load();
  touch(F_ACTIVE);
  unsigned t0 = ms(); int cleared = 0;
  { int r = ksceKernelRegisterSysEventHandler("kfreeze_power", pw_handler, NULL); log_v("power event handler ", (unsigned)r); }
  unsigned seen_ev = 0;
  while (run) {
    ksceKernelDelayThread(10000);
    if (quiet_until && ms() < quiet_until) continue;                 /* shutting down / going to sleep: hands off the card */
    ps_poll();
    if (pw_events != seen_ev) { seen_ev = pw_events; log_v("power events ", seen_ev); log_v("  last (resume<<16 | id) ", pw_last); }
    /* 16/12: 40 ms let VitaXMB's last (red) launch frame show */
    if (!cleared && ms() - t0 > 3000) {   /* 18/12: 15 s made quick restarts count as failures */ cleared = 1; ksceIoRemove(F_PEND); ksceIoRemove(F_STRIKE); log_v("alive 15 s, pending cleared; calls ", calls); }
    ao_flush();
    SceUID g = ksceIoOpen(F_GO, SCE_O_RDONLY, 0);
    if (g >= 0) {
      char tid[16] = {0}; int n = ksceIoRead(g, tid, 15); ksceIoClose(g);
      for (int i = 0; i < 15; i++) if (i >= n || tid[i] < '0' || tid[i] > 'Z') { tid[i] = 0; break; }
      ksceIoRemove(F_GO); window(tid);
      for (int i = 0; i < 16; i++) hp_pre_tid[i] = tid[i]; hp_pre = 1; hp_pre_at = 0;   /* 17/12: the Home panel knows the game from its launch */
    }
    if (hp_req == 1 && !win) home_window();
    if (hp_pre && !win && hp_state < 0) { hp_pre = 0; for (int i = 0; i < 16; i++) hp_tid[i] = hp_pre_tid[i]; if (!hp_mode3) { unsigned t = ms(); if (!hp_composed(0)) hp_compose(0); if (!hp_composed(1)) hp_compose(1); if (ms() - t > 5) log_v("home panel composed ahead, ms ", ms() - t); }
      SceDisplayFrameBufInfo o0, o1; o0.size = o1.size = sizeof(o0);
      unsigned p0 = ksceDisplayGetProcFrameBufInternal(-1, 0, 0, &o0) >= 0 ? (unsigned)o0.pid : 0, p1 = ksceDisplayGetProcFrameBufInternal(-1, 0, 1, &o1) >= 0 ? (unsigned)o1.pid : 0;
      if (p0 && p0 != p1) { hp_game_pid = p0; log_v("home: game pid known ", p0); } else if (!hp_pre_at) { hp_pre_at = ms(); hp_pre = 1; } else if (ms() - hp_pre_at < 5000) hp_pre = 1; else hp_pre_at = 0;
      if (hp_game_pid == p0) hp_pre_at = 0; }
    /* 17/12: the kernel opens the panel itself at the press when the game told by NoLiveArea is on screen (no round trip, ~10 ms) */
    { if (home_presses != hp_seen) { hp_seen = home_presses;
        if (!win && hp_state < 0 && hp_game_pid && (hp_mode3 || hp_composed(0)) && sfb_h >= 0 && hp_uid >= 0) {
          SceDisplayFrameBufInfo o0; o0.size = sizeof(o0);
          if (ksceDisplayGetProcFrameBufInternal(-1, 0, 0, &o0) >= 0 && (unsigned)o0.pid == hp_game_pid) { hp_kopen++; home_window(); } } } }
  }
  return 0;
}

int module_start(SceSize argc, const void *args) {
  (void)argc; (void)args;
  { SceIoStat st; if (ksceIoGetstat(F_LOG, &st) >= 0 && st.st_size > 65536) ksceIoRemove(F_LOG); }   /* v14: the log never grows past 64 KB (it was 1.5 MB) */
  th = ksceKernelCreateThread("kfreeze", thread, 0x40, 0x4000, 0, 0, NULL);
  if (th >= 0) ksceKernelStartThread(th, 0, NULL);
  return SCE_KERNEL_START_SUCCESS;
}
int module_stop(SceSize argc, const void *args) {
  (void)argc; (void)args;
  run = 0;
  if (ao_h >= 0) taiHookReleaseForKernel(ao_h, ao_ref);
  if (aop_h >= 0) taiHookReleaseForKernel(aop_h, aop_ref);
  if (so_h >= 0) taiHookReleaseForKernel(so_h, so_ref);
  if (sfb_h >= 0) taiHookReleaseForKernel(sfb_h, sfb_ref);
  return SCE_KERNEL_STOP_SUCCESS;
}
int _start(SceSize argc, const void *args) __attribute__((weak, alias("module_start")));
