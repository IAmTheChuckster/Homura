/*
 * homura_shim - proxy dsound.dll for HOMURA (Taito Type X, v2.04JPN) on a normal PC.
 *
 * - Replaces the JVS I/O board on COM2 with an emulated one driven by
 *   XInput pads, generic USB (WinMM joystick) pads and the keyboard.
 * - Redirects the hard-coded d:\HMR_RANK.dat, d:\HMR_SYS.dat and d:\income.log files
 *   into <game dir>\save\.
 * - Optional windowed mode (hooks IDirect3D8::CreateDevice / Reset).
 *
 * game.exe imports DSOUND.dll (ordinal 1, DirectSoundCreate) and d3d8.dll, but not dinput8,
 * so this proxy is named dsound.dll and forwards DirectSoundCreate to the system one.
 * It works by patching game.exe's import table at load time; game.exe itself is not modified.
 * Settings: homura_shim.ini next to game.exe (written with defaults on first run).
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <d3d8.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>

/* ================================================================== */
/* config / log                                                        */
/* ================================================================== */
static char g_dir[MAX_PATH];      /* game dir, with trailing '\' */
static char g_ini[MAX_PATH];
static char g_savedir[MAX_PATH];  /* with trailing '\' */
static FILE *g_log;
static int  g_logjvs;
static int  g_rot;                /* [Video] Rotation: 0 = off, 90, 180 or 270 */
static int  g_scan, g_scan_str = 40, g_scan_gap = 2, g_scan_thick = 1, g_scan_vert;   /* [Video] scanline overlay */
static int  g_forcetest;          /* debug: hold the test switch down */
static int  g_windowed;
static int  g_winscale;
static UINT g_adapter;            /* D3D8 adapter (monitor) to use, 0 = primary */
static int  g_fps = 60;           /* frame limiter, 0 = off */
static CRITICAL_SECTION g_logcs;

static void logf_(const char *fmt, ...)
{
    if (!g_log) return;
    EnterCriticalSection(&g_logcs);
    va_list ap; va_start(ap, fmt);
    vfprintf(g_log, fmt, ap); va_end(ap);
    fflush(g_log);
    LeaveCriticalSection(&g_logcs);
}

static int ini_int(const char *sec, const char *key, int def)
{
    return (int)GetPrivateProfileIntA(sec, key, def, g_ini);
}

static const char DEFAULT_INI[] =
"; homura_shim settings. Delete this file to restore defaults.\r\n"
"\r\n"
"[Video]\r\n"
"; 1 = window, 0 = fullscreen (original behaviour)\r\n"
"Windowed=1\r\n"
"\r\n"
"; window size multiplier for windowed mode\r\n"
"WindowScale=1\r\n"
"\r\n"
"; which monitor to use, fullscreen or windowed: 1 = primary, 2 = the next one, ...\r\n"
"; (numbered in Direct3D adapter order; the monitors found are listed in homura_shim.log)\r\n"
"Monitor=1\r\n"
"\r\n"
"; frame limiter, windowed and fullscreen (windowed has no vsync), 0 = off\r\n"
"FrameRate=60\r\n"
"\r\n"
"; Rotation: 0 = off, 90 = turn the picture a quarter turn counter-clockwise (the game draws its\r\n"
"; vertical picture on its side, so 90 stands it upright on a normal landscape screen), 270 = the\r\n"
"; other way, 180 = upside down. The window follows the turned picture. With Windowed=0 and\r\n"
"; rotation on you get a borderless window covering the monitor, the picture centred in it.\r\n"
"Rotation=0\r\n"
"\r\n"
"; scanlines: dark lines drawn over the picture just before it is shown\r\n"
"Scanlines=0\r\n"
"\r\n"
"; how dark the lines are, 0-100\r\n"
"ScanlineStrength=40\r\n"
"\r\n"
"; one line every this many pixels (2 or more) of the picture drawn on: the game's 640x480 frame, or the output with rotation\r\n"
"ScanlineSpacing=2\r\n"
"\r\n"
"; how many pixels thick each dark line is (1 up to ScanlineSpacing minus 1)\r\n"
"ScanlineThickness=1\r\n"
"\r\n"
"; 0 = lines run along the rows of what is drawn on, 1 = along its columns\r\n"
"ScanlineDirection=0\r\n"
"\r\n"
"[Pad]\r\n"
"; XInput (Xbox-style) pads, player 1 = first pad, player 2 = second.\r\n"
"; Values: A B X Y LB RB LT RT BACK START LS RS (empty = unused)\r\n"
"Shot=A\r\n"
"Sword=B\r\n"
"Bomb=RB\r\n"
"\r\n"
"Start=START\r\n"
"Coin=BACK\r\n"
"\r\n"
"Service=\r\n"
"Test=\r\n"
"\r\n"
"; left stick dead zone, 0-32767 (d-pad always works)\r\n"
"DeadZone=12000\r\n"
"\r\n"
"; 1 = swap player 1 and 2 (pads and keyboard). The first connected pad is player 1.\r\n"
"SwapPlayers=0\r\n"
"\r\n"
"[Joystick]\r\n"
"; generic USB pads (WinMM). Button numbers start at 1, 0 = unused.\r\n"
"; Set Enabled=0 if an Xbox pad gets double input.\r\n"
"Enabled=1\r\n"
"\r\n"
"Shot=1\r\n"
"Sword=2\r\n"
"Bomb=6\r\n"
"Start=10\r\n"
"Coin=9\r\n"
"Service=0\r\n"
"Test=0\r\n"
"\r\n"
"[Keyboard]\r\n"
"; player 1, virtual-key codes in hex. Default: arrows, Z = Shot, X = Sword, A = Bomb (Shot+Sword), 1 = start,\r\n"
"; 5 = coin, F1 = service, F2 = test menu\r\n"
"Up=26\r\n"
"Down=28\r\n"
"Left=25\r\n"
"Right=27\r\n"
"\r\n"
"Shot=5A\r\n"
"Sword=58\r\n"
"Bomb=41\r\n"
"\r\n"
"; Quit = exit the game at once (default Esc)\r\n"
"Quit=1B\r\n"
"\r\n"
"Start=31\r\n"
"Coin=35\r\n"
"\r\n"
"Service=70\r\n"
"Test=71\r\n"
"\r\n"
"[Debug]\r\n"
"; 1 = write homura_shim.log (monitors, pads, failed file opens, errors). Off by default.\r\n"
"Log=0\r\n"
"\r\n"
"; 1 = also log every JVS packet (needs Log=1)\r\n"
"LogJVS=0\r\n"
"\r\n"
"; 1 = hold the test switch down (opens the test menu at start)\r\n"
"ForceTest=0\r\n";


/* ================================================================== */
/* input                                                               */
/* ================================================================== */
enum { IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT, IN_SHOT, IN_SWORD, IN_BOMB,
       IN_START, IN_COIN, IN_SERVICE, IN_TEST, IN_COUNT };
static const char *IN_NAMES[IN_COUNT] = { "Up","Down","Left","Right","Shot","Sword",
    "Bomb","Start","Coin","Service","Test" };

typedef struct { WORD wButtons; BYTE bLT, bRT; SHORT sLX, sLY, sRX, sRY; } XPAD;
typedef struct { DWORD dwPacket; XPAD pad; } XSTATE;
typedef DWORD (WINAPI *XInputGetState_t)(DWORD, XSTATE *);
static XInputGetState_t pXInputGetState;

#define XB_UP    0x0001
#define XB_DOWN  0x0002
#define XB_LEFT  0x0004
#define XB_RIGHT 0x0008
#define XB_START 0x0010
#define XB_BACK  0x0020
#define XB_LS    0x0040
#define XB_RS    0x0080
#define XB_LB    0x0100
#define XB_RB    0x0200
#define XB_A     0x1000
#define XB_B     0x2000
#define XB_X     0x4000
#define XB_Y     0x8000
#define XB_LT    0x10000   /* pseudo bits for triggers */
#define XB_RT    0x20000

static DWORD g_xmap[IN_COUNT];     /* XInput mask per input */
static int   g_jmap[IN_COUNT];     /* WinMM button number (1-based) */
static int   g_kmap[IN_COUNT];     /* virtual key, player 1 only */
static int   g_dead;
static int   g_quitkey;             /* virtual key that exits the game, 0 = none */
static int   g_joyon;
static UINT  g_joyid[2] = { (UINT)-1, (UINT)-1 };
static DWORD g_joyscan;
static int   g_xslot[2] = { 0, 1 }; /* XInput slot used by player 1 / 2: connected pads in order */
static int   g_swap;                /* 1 = swap player 1 and 2 */
static DWORD g_gamepid;

static DWORD xname(const char *s)
{
    static const struct { const char *n; DWORD m; } t[] = {
        {"A",XB_A},{"B",XB_B},{"X",XB_X},{"Y",XB_Y},{"LB",XB_LB},{"RB",XB_RB},
        {"LT",XB_LT},{"RT",XB_RT},{"BACK",XB_BACK},{"START",XB_START},{"LS",XB_LS},{"RS",XB_RS} };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!lstrcmpiA(s, t[i].n)) return t[i].m;
    return 0;
}

static void load_input_config(void)
{
    char buf[32];
    for (int i = IN_SHOT; i < IN_COUNT; i++) {
        GetPrivateProfileStringA("Pad", IN_NAMES[i], "", buf, sizeof buf, g_ini);
        g_xmap[i] = xname(buf);
        g_jmap[i] = ini_int("Joystick", IN_NAMES[i], 0);
    }
    for (int i = 0; i < IN_COUNT; i++) {
        GetPrivateProfileStringA("Keyboard", IN_NAMES[i], "0", buf, sizeof buf, g_ini);
        g_kmap[i] = (int)strtol(buf, NULL, 16);
    }
    g_dead  = ini_int("Pad", "DeadZone", 12000);
    g_joyon = ini_int("Joystick", "Enabled", 1);
    GetPrivateProfileStringA("Keyboard", "Quit", "1B", buf, sizeof buf, g_ini);
    g_quitkey = (int)strtol(buf, NULL, 16);

    HMODULE x = LoadLibraryA("xinput1_4.dll");
    if (!x) x = LoadLibraryA("xinput1_3.dll");
    if (!x) x = LoadLibraryA("xinput9_1_0.dll");
    if (x) pXInputGetState = (XInputGetState_t)GetProcAddress(x, "XInputGetState");
    logf_("xinput: %s\n", pXInputGetState ? "available" : "not available");
}

static void scan_joysticks(void)
{
    UINT n = joyGetNumDevs(), found = 0;
    g_joyid[0] = g_joyid[1] = (UINT)-1;
    if (pXInputGetState) {      /* first connected XInput pad = player 1, whatever slot it is in */
        int found2 = 0;
        g_xslot[0] = g_xslot[1] = -1;
        for (DWORD i = 0; i < 4 && found2 < 2; i++) {
            XSTATE st;
            if (pXInputGetState(i, &st) == 0) g_xslot[found2++] = (int)i;
        }
        logf_("input: XInput slots P1=%d P2=%d\n", g_xslot[0], g_xslot[1]);
    }
    for (UINT id = 0; id < n && found < 2; id++) {
        JOYINFOEX ji; memset(&ji, 0, sizeof ji);
        ji.dwSize = sizeof ji; ji.dwFlags = JOY_RETURNALL;
        if (joyGetPosEx(id, &ji) == JOYERR_NOERROR) g_joyid[found++] = id;
    }
    logf_("input: WinMM joysticks P1=%d P2=%d\n", (int)g_joyid[0], (int)g_joyid[1]);
}

static int game_has_focus(void)
{
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == g_gamepid;
}

/* player 0/1 -> bitmask of (1 << IN_*) */
static unsigned read_player(int p)
{
    unsigned m = 0;

    if (pXInputGetState) {
        XSTATE st;
        if (g_xslot[p] >= 0 && pXInputGetState((DWORD)g_xslot[p], &st) == 0) {
            DWORD b = st.pad.wButtons;
            if (st.pad.bLT > 100) b |= XB_LT;
            if (st.pad.bRT > 100) b |= XB_RT;
            if ((b & XB_UP)    || st.pad.sLY >  g_dead) m |= 1u << IN_UP;
            if ((b & XB_DOWN)  || st.pad.sLY < -g_dead) m |= 1u << IN_DOWN;
            if ((b & XB_LEFT)  || st.pad.sLX < -g_dead) m |= 1u << IN_LEFT;
            if ((b & XB_RIGHT) || st.pad.sLX >  g_dead) m |= 1u << IN_RIGHT;
            for (int i = IN_SHOT; i < IN_COUNT; i++)
                if (g_xmap[i] && (b & g_xmap[i])) m |= 1u << i;
        }
    }

    if (g_joyon && g_joyid[p] != (UINT)-1) {
        JOYINFOEX ji; memset(&ji, 0, sizeof ji);
        ji.dwSize = sizeof ji; ji.dwFlags = JOY_RETURNALL;
        if (joyGetPosEx(g_joyid[p], &ji) == JOYERR_NOERROR) {
            /* axes are 0..65535, centre 32767 */
            if (ji.dwYpos < 16384) m |= 1u << IN_UP;
            if (ji.dwYpos > 49151) m |= 1u << IN_DOWN;
            if (ji.dwXpos < 16384) m |= 1u << IN_LEFT;
            if (ji.dwXpos > 49151) m |= 1u << IN_RIGHT;
            if (ji.dwPOV != JOY_POVCENTERED && ji.dwPOV <= 36000) {
                DWORD a = ji.dwPOV;
                if (a >= 31500 || a <= 4500)  m |= 1u << IN_UP;
                if (a >= 4500  && a <= 13500) m |= 1u << IN_RIGHT;
                if (a >= 13500 && a <= 22500) m |= 1u << IN_DOWN;
                if (a >= 22500 && a <= 31500) m |= 1u << IN_LEFT;
            }
            for (int i = IN_SHOT; i < IN_COUNT; i++)
                if (g_jmap[i] > 0 && g_jmap[i] <= 32 && (ji.dwButtons & (1u << (g_jmap[i] - 1))))
                    m |= 1u << i;
        }
    }

    if (p == 0 && game_has_focus()) {
        if (g_quitkey && (GetAsyncKeyState(g_quitkey) & 0x8000)) TerminateProcess(GetCurrentProcess(), 0);
        for (int i = 0; i < IN_COUNT; i++)
            if (g_kmap[i] && (GetAsyncKeyState(g_kmap[i]) & 0x8000)) m |= 1u << i;
    }
    if (m & (1u << IN_BOMB)) m |= (1u << IN_SHOT) | (1u << IN_SWORD);
    m &= ~(1u << IN_BOMB);
    return m;
}

/* ================================================================== */
/* JVS I/O board emulation                                             */
/* ================================================================== */
#define FAKE_COM ((HANDLE)(ULONG_PTR)0x4A565331)   /* "JVS1" */

static CRITICAL_SECTION g_jvscs;
static BYTE  g_addr;              /* 0 = not addressed */
static BYTE  g_rx[1024];          /* bytes waiting for the game to read */
static int   g_rxlen, g_rxpos;
static BYTE  g_last[512];         /* last reply, for 2F retransmit */
static int   g_lastlen;
static int   g_coins[2];
static int   g_coinprev[2];

static const char JVS_ID[] = "SEGA ENTERPRISES,LTD.;I/O BD JVS;837-13551;Ver1.00";

static void dump(const char *tag, const BYTE *b, int n)
{
    if (!g_logjvs) return;
    char line[1600]; int o = 0;
    for (int i = 0; i < n && o < (int)sizeof line - 4; i++) o += sprintf(line + o, "%02X ", b[i]);
    line[o] = 0;
    logf_("%s %s\n", tag, line);
}

/* append one raw byte to the reply, escaping E0/D0 */
static void put_esc(BYTE *out, int *n, BYTE v)
{
    if (v == 0xE0 || v == 0xD0) { out[(*n)++] = 0xD0; out[(*n)++] = (BYTE)(v - 1); }
    else out[(*n)++] = v;
}

static void send_reply(const BYTE *payload, int plen)   /* payload = status + reports */
{
    BYTE out[600]; int n = 0;
    BYTE sum = 0;
    out[n++] = 0xE0;
    put_esc(out, &n, 0x00);                 sum += 0x00;
    put_esc(out, &n, (BYTE)(plen + 1));     sum += (BYTE)(plen + 1);
    for (int i = 0; i < plen; i++) { put_esc(out, &n, payload[i]); sum += payload[i]; }
    put_esc(out, &n, sum);

    memcpy(g_last, out, n); g_lastlen = n;
    if (g_rxlen + n <= (int)sizeof g_rx) { memcpy(g_rx + g_rxlen, out, n); g_rxlen += n; }
    dump("<<", out, n);
}

static void poll_coins(unsigned p0, unsigned p1)
{
    unsigned c[2] = { p0 & (1u << IN_COIN), p1 & (1u << IN_COIN) };
    for (int i = 0; i < 2; i++) {
        if (c[i] && !g_coinprev[i] && g_coins[i] < 0x3FFF) g_coins[i]++;
        g_coinprev[i] = c[i] != 0;
    }
}

/* JVS player byte layout (standard):
 *  byte0: 7 start, 6 service, 5 up, 4 down, 3 left, 2 right, 1 push1, 0 push2
 *  byte1: 7 push3, 6 push4, 5 push5, 4 push6, ...
 * system byte: 7 test */
static void player_bytes(unsigned m, BYTE *b0, BYTE *b1)
{
    BYTE a = 0, b = 0;
    if (m & (1u << IN_START))   a |= 0x80;
    if (m & (1u << IN_SERVICE)) a |= 0x40;
    if (m & (1u << IN_UP))      a |= 0x20;
    if (m & (1u << IN_DOWN))    a |= 0x10;
    if (m & (1u << IN_LEFT))    a |= 0x08;
    if (m & (1u << IN_RIGHT))   a |= 0x04;
    if (m & (1u << IN_SHOT))    a |= 0x02;
    if (m & (1u << IN_SWORD))    a |= 0x01;
    *b0 = a; *b1 = b;
}

/* handle one complete, unescaped request: node, len, data[len-1] (checksum already verified) */
static void jvs_request(BYTE node, const BYTE *d, int n)
{
    BYTE rep[512]; int r = 0;
    int i = 0;

    /* Node 0: Type X-specific commands to the board itself (not standard JVS). The game's
     * XIO library expects a bare report 01 for 04 and 05 (05 takes 2 bytes, e.g. 05 03 E8).
     * Without a reply the game shows "I/O ERROR". */
    if (node == 0x00) {
        rep[r++] = 0x01;
        while (i < n) {
            BYTE cmd = d[i++];
            if (cmd == 0x05) i += 2;
            else if (cmd != 0x04) logf_("jvs: node 0 command %02X (unhandled args)\n", cmd);
            rep[r++] = 0x01;
            if (cmd != 0x04 && cmd != 0x05) break;
        }
        send_reply(rep, r);
        return;
    }

    if (node != 0xFF && (g_addr == 0 || node != g_addr)) return;   /* not for us */

    rep[r++] = 0x01;     /* status: normal */

    if (GetTickCount() - g_joyscan > 3000) { scan_joysticks(); g_joyscan = GetTickCount(); }
    unsigned p0 = read_player(g_swap), p1 = read_player(!g_swap);
    poll_coins(p0, p1);

    while (i < n) {
        BYTE cmd = d[i++];
        switch (cmd) {
        case 0xF0:                               /* reset (arg D9) */
            i++;
            g_addr = 0;
            logf_("jvs: reset\n");
            return;                              /* no reply */
        case 0xF1:                               /* set address */
            g_addr = d[i++];
            logf_("jvs: address %d\n", g_addr);
            rep[r++] = 0x01;
            break;
        case 0xF2:                               /* comm method change */
            i++; rep[r++] = 0x01; break;
        case 0x10: {                             /* ID */
            rep[r++] = 0x01;
            memcpy(rep + r, JVS_ID, sizeof JVS_ID); r += sizeof JVS_ID;
            break; }
        case 0x11: rep[r++] = 0x01; rep[r++] = 0x13; break;   /* command rev 1.3 */
        case 0x12: rep[r++] = 0x01; rep[r++] = 0x30; break;   /* JVS rev 3.0 */
        case 0x13: rep[r++] = 0x01; rep[r++] = 0x10; break;   /* comm ver 1.0 */
        case 0x14: {                                          /* features */
            static const BYTE f[] = {
                0x01, 2, 13, 0,    /* switches: 2 players, 13 buttons */
                0x02, 2, 0, 0,     /* coins: 2 slots */
                0x03, 8, 10, 0,    /* analog: 8 ch, 10 bit */
                0x12, 6, 0, 0,     /* general-purpose outputs */
                0x00 };
            rep[r++] = 0x01;
            memcpy(rep + r, f, sizeof f); r += sizeof f;
            break; }
        case 0x15:                               /* main board ID string */
            while (i < n && d[i]) i++;
            i++;
            rep[r++] = 0x01;
            break;
        case 0x20: {                             /* switch inputs */
            int players = d[i++], bytes = d[i++];
            BYTE b0, b1;
            rep[r++] = 0x01;
            rep[r++] = (g_forcetest || ((p0 | p1) & (1u << IN_TEST))) ? 0x80 : 0x00;
            for (int p = 0; p < players; p++) {
                player_bytes(p == 0 ? p0 : (p == 1 ? p1 : 0), &b0, &b1);
                for (int k = 0; k < bytes; k++) rep[r++] = k == 0 ? b0 : (k == 1 ? b1 : 0);
            }
            break; }
        case 0x21: {                             /* coins */
            int slots = d[i++];
            rep[r++] = 0x01;
            for (int s = 0; s < slots; s++) {
                int c = s < 2 ? g_coins[s] : 0;
                rep[r++] = (BYTE)((c >> 8) & 0x3F);
                rep[r++] = (BYTE)(c & 0xFF);
            }
            break; }
        case 0x22: {                             /* analog */
            int ch = d[i++];
            rep[r++] = 0x01;
            for (int k = 0; k < ch; k++) { rep[r++] = 0x80; rep[r++] = 0x00; }
            break; }
        case 0x2F:                               /* retransmit last reply */
            if (g_lastlen && g_rxlen + g_lastlen <= (int)sizeof g_rx) {
                memcpy(g_rx + g_rxlen, g_last, g_lastlen); g_rxlen += g_lastlen;
            }
            return;
        case 0x30: {                             /* decrease coins */
            int s = d[i] - 1, amt = (d[i + 1] << 8) | d[i + 2];
            i += 3;
            if (s >= 0 && s < 2) { g_coins[s] -= amt; if (g_coins[s] < 0) g_coins[s] = 0; }
            rep[r++] = 0x01;
            break; }
        case 0x31: {                             /* increase coins */
            int s = d[i] - 1, amt = (d[i + 1] << 8) | d[i + 2];
            i += 3;
            if (s >= 0 && s < 2) g_coins[s] += amt;
            rep[r++] = 0x01;
            break; }
        case 0x32: {                             /* general-purpose output */
            int cnt = d[i++]; i += cnt;
            rep[r++] = 0x01;
            break; }
        case 0x37: i += 1; rep[r++] = 0x01; break;      /* GPO bit */
        case 0x38: i += 2; rep[r++] = 0x01; break;      /* GPO byte */
        default:
            logf_("jvs: unknown command %02X (node %02X) - stopping parse\n", cmd, node);
            rep[r++] = 0x02;                     /* report: parameter error */
            i = n;
            break;
        }
    }
    send_reply(rep, r);
}

/* game -> board: raw bytes as written to COM2 */
static void jvs_write(const BYTE *b, DWORD len)
{
    static BYTE pkt[600]; static int plen = 0, inpkt = 0, esc = 0;
    dump(">>", b, (int)len);
    for (DWORD k = 0; k < len; k++) {
        BYTE v = b[k];
        if (v == 0xE0) { inpkt = 1; plen = 0; esc = 0; continue; }
        if (!inpkt) continue;
        if (v == 0xD0) { esc = 1; continue; }
        if (esc) { v++; esc = 0; }
        if (plen < (int)sizeof pkt) pkt[plen++] = v;
        /* pkt: node, len, data..., sum   (len counts data + sum) */
        if (plen >= 2 && plen == pkt[1] + 2) {
            BYTE sum = 0;
            for (int i = 0; i < plen - 1; i++) sum += pkt[i];
            if (sum == pkt[plen - 1]) jvs_request(pkt[0], pkt + 2, pkt[1] - 1);
            else logf_("jvs: bad checksum\n");
            inpkt = 0;
        }
    }
}

/* ================================================================== */
/* kernel32 hooks                                                      */
/* ================================================================== */
static HANDLE (WINAPI *oCreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static BOOL   (WINAPI *oWriteFile)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
static BOOL   (WINAPI *oReadFile)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
static BOOL   (WINAPI *oCloseHandle)(HANDLE);
static BOOL   (WINAPI *oDeleteFileA)(LPCSTR);
static IDirect3D8 *(WINAPI *oDirect3DCreate8)(UINT);

/* a file directly in the root of D: (the arcade's save drive), e.g. d:\HMR_RANK.dat.
 * Deeper paths are left alone: the game folder itself may live on a D: drive. */
static int is_dpath(const char *p)
{
    return p && (p[0] == 'd' || p[0] == 'D') && p[1] == ':' && (p[2] == '\\' || p[2] == '/')
        && p[3] && !strpbrk(p + 3, "\\/");
}

static const char *redirect(const char *p, char *buf)
{
    if (!is_dpath(p)) return p;
    snprintf(buf, MAX_PATH, "%s%s", g_savedir, p + 3);
    return buf;
}

static int is_com2(const char *p)
{
    if (!p) return 0;
    const char *s = p;
    if (!strncmp(s, "\\\\.\\", 4)) s += 4;
    return !lstrcmpiA(s, "COM2");
}

static HANDLE WINAPI hCreateFileA(LPCSTR name, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa,
                                  DWORD disp, DWORD flags, HANDLE tmpl)
{
    if (is_com2(name)) {
        logf_("CreateFileA(%s) -> emulated JVS board\n", name);
        EnterCriticalSection(&g_jvscs);
        g_addr = 0; g_rxlen = g_rxpos = 0;
        LeaveCriticalSection(&g_jvscs);
        return FAKE_COM;
    }
    char buf[MAX_PATH];
    const char *p = redirect(name, buf);
    HANDLE h = oCreateFileA(p, acc, share, sa, disp, flags, tmpl);
    if (p != name || h == INVALID_HANDLE_VALUE)
        logf_("CreateFileA(%s%s%s) -> %s\n", name, p != name ? " => " : "", p != name ? p : "",
              h == INVALID_HANDLE_VALUE ? "FAILED" : "ok");
    return h;
}

static BOOL WINAPI hDeleteFileA(LPCSTR name)
{
    char buf[MAX_PATH];
    return oDeleteFileA(redirect(name, buf));
}

static BOOL WINAPI hWriteFile(HANDLE h, LPCVOID b, DWORD n, LPDWORD w, LPOVERLAPPED ov)
{
    if (h != FAKE_COM) return oWriteFile(h, b, n, w, ov);
    EnterCriticalSection(&g_jvscs);
    jvs_write((const BYTE *)b, n);
    LeaveCriticalSection(&g_jvscs);
    if (w) *w = n;
    return TRUE;
}

static BOOL WINAPI hReadFile(HANDLE h, LPVOID b, DWORD n, LPDWORD rd, LPOVERLAPPED ov)
{
    if (h != FAKE_COM) return oReadFile(h, b, n, rd, ov);
    EnterCriticalSection(&g_jvscs);
    int avail = g_rxlen - g_rxpos;
    int take = avail < (int)n ? avail : (int)n;
    if (take > 0) memcpy(b, g_rx + g_rxpos, take);
    g_rxpos += take;
    if (g_rxpos >= g_rxlen) g_rxpos = g_rxlen = 0;
    LeaveCriticalSection(&g_jvscs);
    if (take == 0) Sleep(1);     /* behave like a serial timeout (a reply is queued at once, so no delay when there is data) */
    if (rd) *rd = (DWORD)take;
    return TRUE;
}

static BOOL WINAPI hCloseHandle(HANDLE h)
{
    if (h == FAKE_COM) { logf_("JVS port closed\n"); return TRUE; }
    return oCloseHandle(h);
}

/* The game centres/hides the cursor and switches the desktop mode as if it owned the screen.
 * In windowed mode none of that may happen, or the mouse is trapped and the desktop is lost. */
static BOOL WINAPI hSetCursorPos(int x, int y) { (void)x; (void)y; return g_windowed ? TRUE : SetCursorPos(x, y); }
static int  WINAPI hShowCursor(BOOL show) { return ShowCursor(g_windowed ? TRUE : show); }
static LONG WINAPI hChangeDisplaySettingsA(DEVMODEA *dm, DWORD fl)
{
    if (g_windowed) { logf_("ChangeDisplaySettingsA blocked\n"); return DISP_CHANGE_SUCCESSFUL; }
    return ChangeDisplaySettingsA(dm, fl);
}

static BOOL WINAPI hSetupComm(HANDLE h, DWORD a, DWORD b) { (void)h; (void)a; (void)b; return TRUE; }
static BOOL WINAPI hGetCommState(HANDLE h, LPDCB d)
{
    (void)h; memset(d, 0, sizeof *d); d->DCBlength = sizeof *d;
    d->BaudRate = 115200; d->ByteSize = 8; return TRUE;
}
static BOOL WINAPI hSetCommState(HANDLE h, LPDCB d) { (void)h; (void)d; return TRUE; }
static BOOL WINAPI hSetCommMask(HANDLE h, DWORD m) { (void)h; (void)m; return TRUE; }
static BOOL WINAPI hGetCommTimeouts(HANDLE h, LPCOMMTIMEOUTS t) { (void)h; memset(t, 0, sizeof *t); return TRUE; }
static BOOL WINAPI hSetCommTimeouts(HANDLE h, LPCOMMTIMEOUTS t) { (void)h; (void)t; return TRUE; }
static BOOL WINAPI hEscapeCommFunction(HANDLE h, DWORD f) { (void)h; (void)f; return TRUE; }
static BOOL WINAPI hGetCommModemStatus(HANDLE h, LPDWORD st)
{
    (void)h;
    /* CTS = JVS sense line: high once our board has an address */
    EnterCriticalSection(&g_jvscs);
    *st = g_addr ? MS_CTS_ON : 0;
    LeaveCriticalSection(&g_jvscs);
    return TRUE;
}
static BOOL WINAPI hClearCommError(HANDLE h, LPDWORD err, LPCOMSTAT cs)
{
    (void)h;
    if (err) *err = 0;
    if (cs) {
        memset(cs, 0, sizeof *cs);
        EnterCriticalSection(&g_jvscs);
        cs->cbInQue = (DWORD)(g_rxlen - g_rxpos);
        LeaveCriticalSection(&g_jvscs);
    }
    return TRUE;
}

/* ================================================================== */
/* Direct3D 8 windowed mode                                            */
/* ================================================================== */
typedef HRESULT (STDMETHODCALLTYPE *CreateDevice_t)(IDirect3D8 *, UINT, D3DDEVTYPE, HWND, DWORD,
                                                    D3DPRESENT_PARAMETERS *, IDirect3DDevice8 **);
typedef HRESULT (STDMETHODCALLTYPE *Reset_t)(IDirect3DDevice8 *, D3DPRESENT_PARAMETERS *);
#define AD(a) ((a) == D3DADAPTER_DEFAULT ? g_adapter : (a))   /* the game asks for the default adapter; use the chosen monitor */
static CreateDevice_t oCreateDevice;
static Reset_t oReset;
static IDirect3D8 *g_d3d;

static void patch_ptr(void **slot, void *val)
{
    DWORD old;
    VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old);
    *slot = val;
    VirtualProtect(slot, sizeof(void *), old, &old);
}

/* Type X games pick a 16-bit (R5G6B5) mode. Windows 10+ hides 16-bit modes unless the
 * DWM8And16BitMitigation compat layer is set, and then the game's mode search finds
 * nothing. So: list every real mode in both 32-bit and 16-bit form, and always create the
 * device with the 32-bit desktop format. */
typedef UINT    (STDMETHODCALLTYPE *GetAdapterModeCount_t)(IDirect3D8 *, UINT);
typedef HRESULT (STDMETHODCALLTYPE *EnumAdapterModes_t)(IDirect3D8 *, UINT, UINT, D3DDISPLAYMODE *);
static GetAdapterModeCount_t oGetAdapterModeCount;
static EnumAdapterModes_t oEnumAdapterModes;

static UINT STDMETHODCALLTYPE hGetAdapterModeCount(IDirect3D8 *d, UINT ad)
{
    return oGetAdapterModeCount(d, AD(ad)) * 2;
}

static HRESULT STDMETHODCALLTYPE hEnumAdapterModes(IDirect3D8 *d, UINT ad, UINT mode, D3DDISPLAYMODE *dm)
{
    UINT real = oGetAdapterModeCount(d, AD(ad));
    if (!real) return D3DERR_INVALIDCALL;
    HRESULT hr = oEnumAdapterModes(d, AD(ad), mode % real, dm);
    if (SUCCEEDED(hr) && mode >= real) dm->Format = D3DFMT_R5G6B5;
    return hr;
}

/* Monitor selection: the game always asks for the default adapter; send every adapter-taking call to the chosen one. */
typedef HRESULT (STDMETHODCALLTYPE *GetAdapterIdentifier_t)(IDirect3D8 *, UINT, DWORD, D3DADAPTER_IDENTIFIER8 *);
typedef HRESULT (STDMETHODCALLTYPE *GetAdapterDisplayMode_t)(IDirect3D8 *, UINT, D3DDISPLAYMODE *);
typedef HRESULT (STDMETHODCALLTYPE *CheckDeviceType_t)(IDirect3D8 *, UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, BOOL);
typedef HRESULT (STDMETHODCALLTYPE *CheckDeviceFormat_t)(IDirect3D8 *, UINT, D3DDEVTYPE, D3DFORMAT, DWORD, D3DRESOURCETYPE, D3DFORMAT);
typedef HRESULT (STDMETHODCALLTYPE *CheckDeviceMultiSampleType_t)(IDirect3D8 *, UINT, D3DDEVTYPE, D3DFORMAT, BOOL, D3DMULTISAMPLE_TYPE);
typedef HRESULT (STDMETHODCALLTYPE *CheckDepthStencilMatch_t)(IDirect3D8 *, UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT);
typedef HRESULT (STDMETHODCALLTYPE *GetDeviceCaps_t)(IDirect3D8 *, UINT, D3DDEVTYPE, D3DCAPS8 *);
static GetAdapterIdentifier_t oGetAdapterIdentifier;
static GetAdapterDisplayMode_t oGetAdapterDisplayMode;
static CheckDeviceType_t oCheckDeviceType;
static CheckDeviceFormat_t oCheckDeviceFormat;
static CheckDeviceMultiSampleType_t oCheckDeviceMultiSampleType;
static CheckDepthStencilMatch_t oCheckDepthStencilMatch;
static GetDeviceCaps_t oGetDeviceCaps;
static HRESULT STDMETHODCALLTYPE hGetAdapterIdentifier(IDirect3D8 *d, UINT ad, DWORD f, D3DADAPTER_IDENTIFIER8 *i) { return oGetAdapterIdentifier(d, AD(ad), f, i); }
static HRESULT STDMETHODCALLTYPE hGetAdapterDisplayMode(IDirect3D8 *d, UINT ad, D3DDISPLAYMODE *m) { return oGetAdapterDisplayMode(d, AD(ad), m); }
static HRESULT STDMETHODCALLTYPE hCheckDeviceType(IDirect3D8 *d, UINT ad, D3DDEVTYPE t, D3DFORMAT a, D3DFORMAT b, BOOL w) { return oCheckDeviceType(d, AD(ad), t, a, b, w); }
static HRESULT STDMETHODCALLTYPE hCheckDeviceFormat(IDirect3D8 *d, UINT ad, D3DDEVTYPE t, D3DFORMAT a, DWORD u, D3DRESOURCETYPE r, D3DFORMAT c) { return oCheckDeviceFormat(d, AD(ad), t, a, u, r, c); }
static HRESULT STDMETHODCALLTYPE hCheckDeviceMultiSampleType(IDirect3D8 *d, UINT ad, D3DDEVTYPE t, D3DFORMAT f, BOOL w, D3DMULTISAMPLE_TYPE m) { return oCheckDeviceMultiSampleType(d, AD(ad), t, f, w, m); }
static HRESULT STDMETHODCALLTYPE hCheckDepthStencilMatch(IDirect3D8 *d, UINT ad, D3DDEVTYPE t, D3DFORMAT a, D3DFORMAT r, D3DFORMAT s) { return oCheckDepthStencilMatch(d, AD(ad), t, a, r, s); }
static HRESULT STDMETHODCALLTYPE hGetDeviceCaps(IDirect3D8 *d, UINT ad, D3DDEVTYPE t, D3DCAPS8 *c) { return oGetDeviceCaps(d, AD(ad), t, c); }

/* Pick the adapter from [Video] Monitor and list what is available. */
static void choose_monitor(IDirect3D8 *d)
{
    UINT n = IDirect3D8_GetAdapterCount(d);
    for (UINT i = 0; i < n; i++) {
        D3DADAPTER_IDENTIFIER8 id; MONITORINFO mi = { sizeof mi };
        HMONITOR hm = IDirect3D8_GetAdapterMonitor(d, i);
        if (SUCCEEDED(IDirect3D8_GetAdapterIdentifier(d, i, 0, &id)) && hm && GetMonitorInfoA(hm, &mi))
            logf_("d3d: monitor %u = %s, %ldx%ld at (%ld,%ld)%s\n", i + 1, id.Description,
                  mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                  mi.rcMonitor.left, mi.rcMonitor.top, (mi.dwFlags & MONITORINFOF_PRIMARY) ? " (primary)" : "");
    }
    int want = ini_int("Video", "Monitor", 1);
    if (want < 1 || (UINT)want > n) {
        logf_("d3d: Monitor=%d is not available (%u found), using monitor 1\n", want, n);
        want = 1;
    }
    g_adapter = (UINT)(want - 1);
    logf_("d3d: using monitor %u\n", g_adapter + 1);
}

static void fix_format(D3DPRESENT_PARAMETERS *pp)
{
    D3DDISPLAYMODE dm;
    if (g_d3d && SUCCEEDED(IDirect3D8_GetAdapterDisplayMode(g_d3d, g_adapter, &dm)))
        pp->BackBufferFormat = dm.Format;
    else
        pp->BackBufferFormat = D3DFMT_X8R8G8B8;
}

static void make_windowed(D3DPRESENT_PARAMETERS *pp, HWND wnd)
{
    fix_format(pp);
    if (!g_windowed && !g_rot) return;
    int w = pp->BackBufferWidth ? (int)pp->BackBufferWidth : 640;
    int h = pp->BackBufferHeight ? (int)pp->BackBufferHeight : 480;
    const int s = g_winscale > 0 ? g_winscale : 1;
    int cw = w * s, ch = h * s;                                  // the window's client size
    RECT mon = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    MONITORINFO mi = { sizeof mi };
    HMONITOR hm = g_d3d ? IDirect3D8_GetAdapterMonitor(g_d3d, g_adapter) : NULL;
    if (hm && GetMonitorInfoA(hm, &mi)) mon = mi.rcMonitor;
    const int borderless = g_rot && !g_windowed;                 // rotation in "fullscreen": a borderless window over the monitor
    if (g_rot) {
        // the game keeps drawing w x h into an off-screen target; the real back buffer is the turned picture's size
        if (g_rot != 180) { cw = h * s; ch = w * s; }
        if (borderless) { cw = mon.right - mon.left; ch = mon.bottom - mon.top; }
        pp->BackBufferWidth = (UINT)cw; pp->BackBufferHeight = (UINT)ch;
        pp->EnableAutoDepthStencil = FALSE;                      // one depth buffer big enough for both passes is made separately
        pp->MultiSampleType = D3DMULTISAMPLE_NONE;
    }
    pp->Windowed = TRUE;
    pp->FullScreen_RefreshRateInHz = 0;
    pp->FullScreen_PresentationInterval = 0;
    if (pp->SwapEffect == D3DSWAPEFFECT_FLIP) pp->SwapEffect = D3DSWAPEFFECT_DISCARD;

    if (wnd) {
        if (borderless) {
            SetWindowLongA(wnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
            SetWindowLongA(wnd, GWL_EXSTYLE, 0);
            SetWindowPos(wnd, HWND_TOP, mon.left, mon.top, cw, ch, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        } else {
            RECT rc = { 0, 0, cw, ch };
            LONG style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE;
            SetWindowLongA(wnd, GWL_STYLE, style);
            SetWindowLongA(wnd, GWL_EXSTYLE, 0);
            AdjustWindowRect(&rc, (DWORD)style, FALSE);
            int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
            int x = mon.left + ((mon.right - mon.left) - ww) / 2, y = mon.top + ((mon.bottom - mon.top) - wh) / 2;
            if (x < mon.left) x = mon.left;
            if (y < mon.top) y = mon.top;
            SetWindowPos(wnd, HWND_NOTOPMOST, x, y, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        }
        SetWindowTextA(wnd, "HOMURA");
    }
    logf_("d3d: %s %dx%d client, game %dx%d (x%d, rotation %d)\n", borderless ? "borderless" : "windowed", cw, ch, w, h, g_winscale, g_rot);
}

/* ---- scanlines -------------------------------------------------------------------------------------------------- */
/* Thin dark alpha-blended strips drawn over a finished frame with the fixed-function pipeline. */
typedef HRESULT (STDMETHODCALLTYPE *Present_t)(IDirect3DDevice8 *, const RECT *, const RECT *, HWND, const RGNDATA *);
typedef HRESULT (STDMETHODCALLTYPE *GetBackBuffer_t)(IDirect3DDevice8 *, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface8 **);
static Present_t oPresent;
static GetBackBuffer_t oGetBackBuffer;

typedef struct { float x, y, z, rhw; DWORD color; } SLVERT;
typedef struct { float x, y, z, rhw, u, v; } RTVERT;
#define SL_FVF       (D3DFVF_XYZRHW | D3DFVF_DIFFUSE)
#define RT_FVF       (D3DFVF_XYZRHW | D3DFVF_TEX1)
#define SL_MAX_LINES 2048

/* Draws the strips over a W x H target (current render target and viewport), inside the caller's scene and state block. */
static void scan_draw(IDirect3DDevice8 *dev, UINT W, UINT H)
{
    static SLVERT v[SL_MAX_LINES * 6];
    const float fw = (float)W, fh = (float)H;
    const DWORD col = D3DCOLOR_ARGB((DWORD)((g_scan_str * 255 + 50) / 100), 0, 0, 0);
    int len = g_scan_vert ? (int)W : (int)H, n = 0;
    if (len > 4096) len = 4096;
    const float th = (float)g_scan_thick;
    for (int p = g_scan_gap - g_scan_thick; p < len; p += g_scan_gap) {   // each period is bright rows first, then g_scan_thick dark ones
        float x0 = -0.5f, x1 = fw - 0.5f, y0 = (float)p - 0.5f, y1 = (float)p + th - 0.5f;     // pixel centres sit on whole numbers
        if (g_scan_vert) { x0 = (float)p - 0.5f; x1 = (float)p + th - 0.5f; y0 = -0.5f; y1 = fh - 0.5f; }
        const SLVERT q[6] = { { x0, y0, 0, 1, col }, { x1, y0, 0, 1, col }, { x0, y1, 0, 1, col },
                              { x1, y0, 0, 1, col }, { x1, y1, 0, 1, col }, { x0, y1, 0, 1, col } };
        memcpy(&v[n], q, sizeof q);
        n += 6;
    }
    if (!n) return;
    IDirect3DDevice8_SetVertexShader(dev, SL_FVF);
    IDirect3DDevice8_SetPixelShader(dev, 0);
    IDirect3DDevice8_SetTexture(dev, 0, NULL);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_ZWRITEENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_SPECULARENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_STENCILENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_FILLMODE, D3DFILL_SOLID);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0xF);
    IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, (UINT)(n / 3), v, sizeof(SLVERT));
}

/* Scanlines on the game's own frame (no rotation): capture all state, draw, put every bit of it back. */
static void draw_scanlines(IDirect3DDevice8 *dev)
{
    static int said;
    IDirect3DSurface8 *rt = NULL;
    D3DSURFACE_DESC sd;
    D3DVIEWPORT8 oldvp, vp;
    DWORD block = 0;
    if (g_scan_str <= 0) return;
    if (FAILED(IDirect3DDevice8_GetRenderTarget(dev, &rt)) || !rt) return;
    const HRESULT got = IDirect3DSurface8_GetDesc(rt, &sd);
    IDirect3DSurface8_Release(rt);
    if (FAILED(got) || !sd.Width || !sd.Height) return;
    if (FAILED(IDirect3DDevice8_CreateStateBlock(dev, D3DSBT_ALL, &block))) {
        if (!said) { said = 1; logf_("scanlines: CreateStateBlock failed, overlay skipped\n"); }
        return;
    }
    const int haveVp = SUCCEEDED(IDirect3DDevice8_GetViewport(dev, &oldvp));
    vp.X = 0; vp.Y = 0; vp.Width = sd.Width; vp.Height = sd.Height; vp.MinZ = 0.0f; vp.MaxZ = 1.0f;
    IDirect3DDevice8_SetViewport(dev, &vp);
    if (SUCCEEDED(IDirect3DDevice8_BeginScene(dev))) {
        scan_draw(dev, sd.Width, sd.Height);
        IDirect3DDevice8_EndScene(dev);
    }
    IDirect3DDevice8_ApplyStateBlock(dev, block);
    IDirect3DDevice8_DeleteStateBlock(dev, block);
    if (haveVp) IDirect3DDevice8_SetViewport(dev, &oldvp);
}

/* ---- rotation --------------------------------------------------------------------------------------------------- */
/* The game draws into an off-screen render target (what it gets for "the back buffer"); at Present that picture is drawn,
   turned, onto the real back buffer, which is the size of the turned picture. One extra textured quad per frame on the GPU,
   so no extra frame of delay. One depth buffer, big enough for both passes, is shared by both. */
static IDirect3DTexture8 *g_offtex;
static IDirect3DSurface8 *g_offsurf, *g_realbb, *g_ds;
static UINT g_offw, g_offh, g_realw, g_realh;
static int g_rot_ok;

static void rot_release(void)
{
    if (g_offsurf) IDirect3DSurface8_Release(g_offsurf);
    if (g_offtex)  IDirect3DTexture8_Release(g_offtex);
    if (g_realbb)  IDirect3DSurface8_Release(g_realbb);
    if (g_ds)      IDirect3DSurface8_Release(g_ds);
    g_offsurf = NULL; g_offtex = NULL; g_realbb = NULL; g_ds = NULL;
    g_rot_ok = 0;
}

/* `game` holds the game's own parameters (its 640x480 size, depth format); `real` the parameters of the real device. */
static void rot_create(IDirect3DDevice8 *dev, const D3DPRESENT_PARAMETERS *game, const D3DPRESENT_PARAMETERS *real)
{
    g_offw = game->BackBufferWidth ? game->BackBufferWidth : 640;
    g_offh = game->BackBufferHeight ? game->BackBufferHeight : 480;
    g_realw = real->BackBufferWidth; g_realh = real->BackBufferHeight;
    HRESULT hr = IDirect3DDevice8_CreateTexture(dev, g_offw, g_offh, 1, D3DUSAGE_RENDERTARGET, real->BackBufferFormat, D3DPOOL_DEFAULT, &g_offtex);
    if (SUCCEEDED(hr)) hr = IDirect3DTexture8_GetSurfaceLevel(g_offtex, 0, &g_offsurf);
    if (SUCCEEDED(hr)) hr = oGetBackBuffer(dev, 0, D3DBACKBUFFER_TYPE_MONO, &g_realbb);
    if (SUCCEEDED(hr) && game->EnableAutoDepthStencil) {
        const UINT dw = g_offw > g_realw ? g_offw : g_realw, dh = g_offh > g_realh ? g_offh : g_realh;
        hr = IDirect3DDevice8_CreateDepthStencilSurface(dev, dw, dh, game->AutoDepthStencilFormat, D3DMULTISAMPLE_NONE, &g_ds);
    }
    if (SUCCEEDED(hr)) hr = IDirect3DDevice8_SetRenderTarget(dev, g_offsurf, g_ds);
    if (FAILED(hr)) { logf_("rotation: could not set up the off-screen target (%08lX), rotation is off\n", (unsigned long)hr); rot_release(); return; }
    g_rot_ok = 1;
    logf_("rotation: %d, game %ux%u drawn off-screen, real back buffer %ux%u\n", g_rot, g_offw, g_offh, g_realw, g_realh);
}

static HRESULT rot_present(IDirect3DDevice8 *dev, const RECT *src, const RECT *dst, HWND wnd, const RGNDATA *rgn)
{
    DWORD block = 0;
    D3DVIEWPORT8 oldvp, vp;
    const int haveVp = SUCCEEDED(IDirect3DDevice8_GetViewport(dev, &oldvp));
    const int haveBlock = SUCCEEDED(IDirect3DDevice8_CreateStateBlock(dev, D3DSBT_ALL, &block));
    if (SUCCEEDED(IDirect3DDevice8_SetRenderTarget(dev, g_realbb, g_ds))) {
        vp.X = 0; vp.Y = 0; vp.Width = g_realw; vp.Height = g_realh; vp.MinZ = 0.0f; vp.MaxZ = 1.0f;
        IDirect3DDevice8_SetViewport(dev, &vp);
        IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);      // the bars beside the turned picture
        if (SUCCEEDED(IDirect3DDevice8_BeginScene(dev))) {
            // the picture's size once turned, fitted into the back buffer and centred
            const float pw = (float)(g_rot == 180 ? g_offw : g_offh), ph = (float)(g_rot == 180 ? g_offh : g_offw);
            float sc = (float)g_realw / pw; if ((float)g_realh / ph < sc) sc = (float)g_realh / ph;
            const float dw = pw * sc, dh = ph * sc;
            const float x0 = floorf(((float)g_realw - dw) * 0.5f) - 0.5f, y0 = floorf(((float)g_realh - dh) * 0.5f) - 0.5f;
            const float x1 = x0 + dw, y1 = y0 + dh;
            // texture coordinates of the destination's top-left, top-right, bottom-left, bottom-right corners
            static const float uv[3][8] = {
                { 1, 0,  1, 1,  0, 0,  0, 1 },      // 90: the picture turned a quarter turn counter-clockwise
                { 1, 1,  0, 1,  1, 0,  0, 0 },      // 180
                { 0, 1,  0, 0,  1, 1,  1, 0 } };    // 270: a quarter turn clockwise
            const float *t = uv[g_rot == 90 ? 0 : g_rot == 180 ? 1 : 2];
            const RTVERT q[4] = { { x0, y0, 0, 1, t[0], t[1] }, { x1, y0, 0, 1, t[2], t[3] },
                                  { x0, y1, 0, 1, t[4], t[5] }, { x1, y1, 0, 1, t[6], t[7] } };
            IDirect3DDevice8_SetVertexShader(dev, RT_FVF);
            IDirect3DDevice8_SetPixelShader(dev, 0);
            IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8 *)g_offtex);
            IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
            IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_MINFILTER, D3DTEXF_LINEAR);
            IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
            IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
            IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
            IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_ZWRITEENABLE, FALSE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_SPECULARENABLE, FALSE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_STENCILENABLE, FALSE);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_FILLMODE, D3DFILL_SOLID);
            IDirect3DDevice8_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0xF);
            IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(RTVERT));
            if (g_scan && g_scan_str > 0) scan_draw(dev, g_realw, g_realh);          // crisp, at the output's own resolution
            IDirect3DDevice8_EndScene(dev);
        }
    }
    const HRESULT hr = oPresent(dev, src, dst, wnd, rgn);
    IDirect3DDevice8_SetTexture(dev, 0, NULL);
    IDirect3DDevice8_SetRenderTarget(dev, g_offsurf, g_ds);                    // back to the game's picture; this resets the viewport
    if (haveBlock) { IDirect3DDevice8_ApplyStateBlock(dev, block); IDirect3DDevice8_DeleteStateBlock(dev, block); }
    if (haveVp) IDirect3DDevice8_SetViewport(dev, &oldvp);
    return hr;
}

/* Frame limiter. Windowed Direct3D 8 has no vsync, so the game would run flat out (too fast, one core
 * at 100%). Limit Present() to g_fps: sleep for most of the wait, then yield for the last bit. */
static void frame_limit(void)
{
    static LARGE_INTEGER freq, next;
    if (g_fps <= 0) return;
    LARGE_INTEGER now;
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&next); }
    LONGLONG step = freq.QuadPart / g_fps;
    next.QuadPart += step;
    QueryPerformanceCounter(&now);
    if (next.QuadPart < now.QuadPart - step * 4) next = now;      /* fell behind: resync */
    for (;;) {
        QueryPerformanceCounter(&now);
        LONGLONG left = next.QuadPart - now.QuadPart;
        if (left <= 0) break;
        if (left > freq.QuadPart / 500) Sleep(1); else SwitchToThread();
    }
}

static HRESULT STDMETHODCALLTYPE hPresent(IDirect3DDevice8 *dev, const RECT *src, const RECT *dst, HWND wnd, const RGNDATA *rgn)
{
    HRESULT hr;
    if (g_rot_ok) hr = rot_present(dev, src, dst, wnd, rgn);
    else { draw_scanlines(dev); hr = oPresent(dev, src, dst, wnd, rgn); }
    frame_limit();
    return hr;
}

/* The game asks for "the back buffer" to draw into: hand it the off-screen target. */
static HRESULT STDMETHODCALLTYPE hGetBackBuffer(IDirect3DDevice8 *dev, UINT idx, D3DBACKBUFFER_TYPE type, IDirect3DSurface8 **out)
{
    if (g_rot_ok && idx == 0 && out) { *out = g_offsurf; IDirect3DSurface8_AddRef(g_offsurf); return S_OK; }
    return oGetBackBuffer(dev, idx, type, out);
}

static HRESULT STDMETHODCALLTYPE hReset(IDirect3DDevice8 *dev, D3DPRESENT_PARAMETERS *pp)
{
    const D3DPRESENT_PARAMETERS game = *pp;
    if (g_rot) rot_release();                                   // default-pool surfaces must be gone before a Reset
    make_windowed(pp, pp->hDeviceWindow);
    const D3DPRESENT_PARAMETERS real = *pp;
    const HRESULT hr = oReset(dev, pp);
    if (g_rot) {
        pp->BackBufferWidth = game.BackBufferWidth; pp->BackBufferHeight = game.BackBufferHeight;      // the game keeps its own view
        pp->EnableAutoDepthStencil = game.EnableAutoDepthStencil; pp->MultiSampleType = game.MultiSampleType;
        if (SUCCEEDED(hr)) rot_create(dev, &game, &real);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hCreateDevice(IDirect3D8 *d3d, UINT ad, D3DDEVTYPE type, HWND focus,
                                               DWORD flags, D3DPRESENT_PARAMETERS *pp, IDirect3DDevice8 **out)
{
    logf_("d3d: CreateDevice %ux%u fmt %d windowed %d\n", pp->BackBufferWidth, pp->BackBufferHeight,
          pp->BackBufferFormat, pp->Windowed);
    const D3DPRESENT_PARAMETERS game = *pp;
    make_windowed(pp, pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    const D3DPRESENT_PARAMETERS real = *pp;
    HRESULT hr = oCreateDevice(d3d, AD(ad), type, focus, flags, pp, out);
    logf_("d3d: CreateDevice -> %08lX\n", (unsigned long)hr);
    if (g_rot) {                                                // the game keeps its own view of its back buffer
        pp->BackBufferWidth = game.BackBufferWidth; pp->BackBufferHeight = game.BackBufferHeight;
        pp->EnableAutoDepthStencil = game.EnableAutoDepthStencil; pp->MultiSampleType = game.MultiSampleType;
    }
    if (SUCCEEDED(hr) && *out && !oReset) {
        oReset = (Reset_t)(*out)->lpVtbl->Reset;
        patch_ptr((void **)&(*out)->lpVtbl->Reset, (void *)hReset);
    }
    if (SUCCEEDED(hr) && *out && !oPresent) {
        oPresent = (Present_t)(*out)->lpVtbl->Present;
        patch_ptr((void **)&(*out)->lpVtbl->Present, (void *)hPresent);
        if (g_scan) logf_("scanlines: on, strength %d, every %d px, %s\n", g_scan_str, g_scan_gap, g_scan_vert ? "vertical" : "horizontal");
    }
    if (SUCCEEDED(hr) && *out && g_rot && !oGetBackBuffer) {
        oGetBackBuffer = (GetBackBuffer_t)(*out)->lpVtbl->GetBackBuffer;
        patch_ptr((void **)&(*out)->lpVtbl->GetBackBuffer, (void *)hGetBackBuffer);
    }
    if (SUCCEEDED(hr) && *out && g_rot) rot_create(*out, &game, &real);
    return hr;
}

static IDirect3D8 *WINAPI hDirect3DCreate8(UINT sdk)
{
    IDirect3D8 *d = oDirect3DCreate8(sdk);
    if (d && !oCreateDevice) {
        g_d3d = d;
        oCreateDevice = (CreateDevice_t)d->lpVtbl->CreateDevice;
        oGetAdapterModeCount = (GetAdapterModeCount_t)d->lpVtbl->GetAdapterModeCount;
        oEnumAdapterModes = (EnumAdapterModes_t)d->lpVtbl->EnumAdapterModes;
        choose_monitor(d);
        oGetAdapterIdentifier = (GetAdapterIdentifier_t)d->lpVtbl->GetAdapterIdentifier;
        oGetAdapterDisplayMode = (GetAdapterDisplayMode_t)d->lpVtbl->GetAdapterDisplayMode;
        oCheckDeviceType = (CheckDeviceType_t)d->lpVtbl->CheckDeviceType;
        oCheckDeviceFormat = (CheckDeviceFormat_t)d->lpVtbl->CheckDeviceFormat;
        oCheckDeviceMultiSampleType = (CheckDeviceMultiSampleType_t)d->lpVtbl->CheckDeviceMultiSampleType;
        oCheckDepthStencilMatch = (CheckDepthStencilMatch_t)d->lpVtbl->CheckDepthStencilMatch;
        oGetDeviceCaps = (GetDeviceCaps_t)d->lpVtbl->GetDeviceCaps;
        patch_ptr((void **)&d->lpVtbl->GetAdapterIdentifier, (void *)hGetAdapterIdentifier);
        patch_ptr((void **)&d->lpVtbl->GetAdapterDisplayMode, (void *)hGetAdapterDisplayMode);
        patch_ptr((void **)&d->lpVtbl->CheckDeviceType, (void *)hCheckDeviceType);
        patch_ptr((void **)&d->lpVtbl->CheckDeviceFormat, (void *)hCheckDeviceFormat);
        patch_ptr((void **)&d->lpVtbl->CheckDeviceMultiSampleType, (void *)hCheckDeviceMultiSampleType);
        patch_ptr((void **)&d->lpVtbl->CheckDepthStencilMatch, (void *)hCheckDepthStencilMatch);
        patch_ptr((void **)&d->lpVtbl->GetDeviceCaps, (void *)hGetDeviceCaps);
        patch_ptr((void **)&d->lpVtbl->CreateDevice, (void *)hCreateDevice);
        patch_ptr((void **)&d->lpVtbl->GetAdapterModeCount, (void *)hGetAdapterModeCount);
        patch_ptr((void **)&d->lpVtbl->EnumAdapterModes, (void *)hEnumAdapterModes);
    }
    return d;
}

/* ================================================================== */
/* IAT patching                                                        */
/* ================================================================== */
static int hook_iat(HMODULE mod, const char *dll, const char *fn, void *hook, void **orig)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return 0;
    for (IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); imp->Name; imp++) {
        if (lstrcmpiA((char *)(base + imp->Name), dll)) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA *addrs = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, addrs++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
            if (strcmp((char *)ibn->Name, fn)) continue;
            if (orig) *orig = (void *)addrs->u1.Function;
            patch_ptr((void **)&addrs->u1.Function, hook);
            return 1;
        }
    }
    return 0;
}

#define HOOK(dll, name) do { \
        if (!hook_iat(exe, dll, #name, (void *)h##name, (void **)&o##name)) logf_("hook %s!%s: not found\n", dll, #name); \
    } while (0)
#define HOOKN(dll, name) do { \
        if (!hook_iat(exe, dll, #name, (void *)h##name, NULL)) logf_("hook %s!%s: not found\n", dll, #name); \
    } while (0)

static void install(void)
{
    HMODULE exe = GetModuleHandleA(NULL);
    char *slash;

    GetModuleFileNameA(exe, g_dir, sizeof g_dir);
    if ((slash = strrchr(g_dir, '\\'))) slash[1] = 0;
    snprintf(g_ini, sizeof g_ini, "%shomura_shim.ini", g_dir);
    snprintf(g_savedir, sizeof g_savedir, "%ssave\\", g_dir);
    CreateDirectoryA(g_savedir, NULL);

    if (GetFileAttributesA(g_ini) == INVALID_FILE_ATTRIBUTES) {
        FILE *f = fopen(g_ini, "wb");
        if (f) { fwrite(DEFAULT_INI, 1, sizeof DEFAULT_INI - 1, f); fclose(f); }
    }
    if (ini_int("Debug", "Log", 0)) {            /* logging is off unless asked for: no log file is created */
        char logpath[MAX_PATH];
        snprintf(logpath, sizeof logpath, "%shomura_shim.log", g_dir);
        g_log = fopen(logpath, "w");
    }
    g_windowed = ini_int("Video", "Windowed", 1);
    g_winscale = ini_int("Video", "WindowScale", 1);
    g_logjvs   = ini_int("Debug", "LogJVS", 0);
    g_forcetest = ini_int("Debug", "ForceTest", 0);
    g_swap     = ini_int("Pad", "SwapPlayers", 0) ? 1 : 0;
    g_fps      = ini_int("Video", "FrameRate", 60);
    g_rot      = ini_int("Video", "Rotation", 0);
    if (g_rot != 90 && g_rot != 180 && g_rot != 270) g_rot = 0;
    g_scan     = ini_int("Video", "Scanlines", 0);
    g_scan_str = ini_int("Video", "ScanlineStrength", 40);
    g_scan_gap = ini_int("Video", "ScanlineSpacing", 2);
    g_scan_thick = ini_int("Video", "ScanlineThickness", 1);
    g_scan_vert = ini_int("Video", "ScanlineDirection", 0) != 0;
    if (g_scan_gap < 2) g_scan_gap = 2;
    if (g_scan_gap > 64) g_scan_gap = 64;
    if (g_scan_thick < 1) g_scan_thick = 1;
    if (g_scan_thick > g_scan_gap - 1) g_scan_thick = g_scan_gap - 1;
    if (g_scan_str > 100) g_scan_str = 100;
    timeBeginPeriod(1);          /* 1 ms timer: Sleep(1) really sleeps 1 ms, not up to 15, for input polling and the frame limiter */
    g_gamepid  = GetCurrentProcessId();
    load_input_config();
    /* joystick scan is deferred to the first input poll: WinMM joy* calls are not safe under the loader lock in DllMain */
    g_joyid[0] = g_joyid[1] = (UINT)-1; g_joyscan = GetTickCount() - 10000;
    logf_("homura_shim: dir %s, save %s, windowed %d\n", g_dir, g_savedir, g_windowed);

    HOOK("KERNEL32.dll", CreateFileA);
    HOOK("KERNEL32.dll", WriteFile);
    HOOK("KERNEL32.dll", ReadFile);
    HOOK("KERNEL32.dll", CloseHandle);
    HOOK("KERNEL32.dll", DeleteFileA);
    HOOKN("USER32.dll", SetCursorPos);
    HOOKN("USER32.dll", ShowCursor);
    HOOKN("USER32.dll", ChangeDisplaySettingsA);
    HOOKN("KERNEL32.dll", SetupComm);
    HOOKN("KERNEL32.dll", GetCommState);
    HOOKN("KERNEL32.dll", SetCommState);
    HOOKN("KERNEL32.dll", SetCommMask);
    HOOKN("KERNEL32.dll", GetCommTimeouts);
    HOOKN("KERNEL32.dll", SetCommTimeouts);
    HOOKN("KERNEL32.dll", EscapeCommFunction);
    HOOKN("KERNEL32.dll", GetCommModemStatus);
    HOOKN("KERNEL32.dll", ClearCommError);
    HOOK("d3d8.dll", Direct3DCreate8);
}

/* ================================================================== */
/* dsound proxy                                                        */
/* ================================================================== */
typedef HRESULT (WINAPI *DSCreate_t)(const GUID *, void **, IUnknown *);
static DSCreate_t pRealDSCreate;

__declspec(dllexport) HRESULT WINAPI DirectSoundCreate(const GUID *guid, void **out, IUnknown *outer)
{
    if (!pRealDSCreate) {
        char path[MAX_PATH];
        GetSystemDirectoryA(path, sizeof path);   /* SysWOW64 for this 32-bit process */
        strcat(path, "\\dsound.dll");
        HMODULE real = LoadLibraryA(path);
        if (real) pRealDSCreate = (DSCreate_t)GetProcAddress(real, "DirectSoundCreate");
        if (!pRealDSCreate) return E_FAIL;
    }
    return pRealDSCreate(guid, out, outer);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID res)
{
    (void)res;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_logcs);
        InitializeCriticalSection(&g_jvscs);
        install();
    }
    return TRUE;
}
