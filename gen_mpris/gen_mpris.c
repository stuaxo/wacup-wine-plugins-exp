/* gen_mpris: media-session integration for WACUP.
 *   - Under Wine: publishes the MPRIS 2 D-Bus interface (org.mpris.MediaPlayer2.wacup) so the desktop's media
 *     keys / applets / playerctl can see and control WACUP. Wine 10's Winsock has no AF_UNIX, so the plugin runs
 *     a loopback TCP server (token-protected) and starts gen_mpris_bridge.py with `start /unix`; the bridge owns
 *     the D-Bus name and relays commands back.
 *   - Everywhere (real Windows; also tried under Wine): the Windows System Media Transport Controls (SMTC) via
 *     ISystemMediaTransportControlsInterop::GetForWindow on WACUP's main window: title/artist/album, play state and
 *     the media-key / overlay buttons.
 * Config gen_mpris.ini ([gen_mpris] mpris=1 smtc=1 python=/usr/bin/python3 log=0); Configure button = checkboxes.
 * Build: see build.sh. Plugin file must be named gen_*.dll. Polls WACUP over the classic Winamp IPC every 250ms. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define WIDL_using_Windows_Foundation
#define WIDL_using_Windows_Media
#define _CRT_RAND_S
#include <initguid.h>
#include <winsock2.h>
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.media.h>
#include <systemmediatransportcontrolsinterop.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <wchar.h>

typedef struct { int version; char *description; int (*init)(void); void (*config)(void); void (*quit)(void);
                 HWND hwndParent; HINSTANCE hDllInstance; } winampGeneralPurposePlugin;
static winampGeneralPurposePlugin plug;

/* ---- Winamp / WACUP IPC ---- */
#define WM_WA_IPC WM_USER
#define IPC_ISPLAYING 104
#define IPC_GETOUTPUTTIME 105
#define IPC_JUMPTOTIME 106
#define IPC_SETVOLUME 122
#define IPC_GETLISTLENGTH 124
#define IPC_GETLISTPOS 125
#define IPC_GETPLAYLISTTITLEW 213
#define IPC_GETPLAYLISTFILEW 214
#define IPC_GET_SHUFFLE 250
#define IPC_GET_REPEAT 251
#define IPC_SET_SHUFFLE 252
#define IPC_SET_REPEAT 253
#define CMD_PREV 40044
#define CMD_PLAY 40045
#define CMD_PAUSE 40046
#define CMD_STOP 40047
#define CMD_NEXT 40048
static LRESULT ipc(WPARAM w, LPARAM l) { return SendMessageW(plug.hwndParent, WM_WA_IPC, w, l); }

/* ---- config / logging ---- */
static int cfg_mpris = 1, cfg_smtc = 1, cfg_log = 0, on_wine;
static char cfg_python[260] = "/usr/bin/python3";
static wchar_t dir[MAX_PATH], inipath[MAX_PATH]; static FILE *lg;
static void logf_(const char *fmt, ...) { if (!lg) return; va_list a; va_start(a, fmt); vfprintf(lg, fmt, a); va_end(a); fputc('\n', lg); fflush(lg); }

/* ---- state ---- */
typedef struct { int play; long long pos_us, len_us; int vol, shuffle, repeat, can_prev, can_next, listpos; wchar_t file[MAX_PATH], title[512]; } State;
static State cur, sent; static DWORD sent_tick; static int dirty = 1, meta_dirty = 1, track_serial;

static const char *status_str(int p) { return p == 1 ? "Playing" : p == 3 ? "Paused" : "Stopped"; }

static void read_state(State *s)
{
    memset(s, 0, sizeof *s);
    s->play = (int)ipc(0, IPC_ISPLAYING);
    int pos_ms = (int)ipc(0, IPC_GETOUTPUTTIME), len_s = (int)ipc(1, IPC_GETOUTPUTTIME);
    s->pos_us = pos_ms > 0 ? (long long)pos_ms * 1000 : 0; s->len_us = len_s > 0 ? (long long)len_s * 1000000 : 0;
    int v = (int)ipc((WPARAM)-666, IPC_SETVOLUME); s->vol = v < 0 ? 0 : v > 255 ? 1000 : v * 1000 / 255;
    s->shuffle = ipc(0, IPC_GET_SHUFFLE) ? 1 : 0; s->repeat = ipc(0, IPC_GET_REPEAT) ? 2 : 0;
    int n = (int)ipc(0, IPC_GETLISTLENGTH); s->listpos = (int)ipc(0, IPC_GETLISTPOS);
    s->can_prev = n > 0 && (s->listpos > 0 || s->repeat); s->can_next = n > 0 && (s->listpos < n - 1 || s->repeat);
    if (n > 0 && s->listpos >= 0 && s->listpos < n) {
        const wchar_t *f = (const wchar_t *)ipc(s->listpos, IPC_GETPLAYLISTFILEW), *t = (const wchar_t *)ipc(s->listpos, IPC_GETPLAYLISTTITLEW);
        if (f && !IsBadReadPtr(f, 2)) wcsncpy(s->file, f, MAX_PATH - 1);
        if (t && !IsBadReadPtr(t, 2)) wcsncpy(s->title, t, 511);
    }
}

/* ---- text helpers ---- */
static void utf8(const wchar_t *w, char *out, int cap) { int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL); if (n <= 0) out[0] = 0; }
static void esc(const char *in, char *out, int cap)
{ int o = 0; for (; *in && o < cap - 3; in++) { if (*in == '\t') { out[o++] = '\\'; out[o++] = 't'; } else if (*in == '\n' || *in == '\r') { out[o++] = '\\'; out[o++] = 'n'; }
    else if (*in == '\\') { out[o++] = '\\'; out[o++] = '\\'; } else out[o++] = *in; } out[o] = 0; }
/* "Artist - Title" is WACUP's default title format; split on the first " - " */
static void split_title(const wchar_t *full, wchar_t *artist, wchar_t *title, int cap)
{ const wchar_t *p = wcsstr(full, L" - "); artist[0] = 0;
  if (p && p != full) { int n = (int)(p - full); if (n >= cap) n = cap - 1; wcsncpy(artist, full, n); artist[n] = 0; wcsncpy(title, p + 3, cap - 1); title[cap - 1] = 0; }
  else { wcsncpy(title, full, cap - 1); title[cap - 1] = 0; } }
static void file_uri(const wchar_t *path, char *out, int cap)
{
    char p8[1024] = ""; out[0] = 0; if (!path[0]) return;
    if (wcsstr(path, L"://")) { utf8(path, out, cap); return; }
    if (on_wine) {
        char *(*gunix)(LPCWSTR) = (void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "wine_get_unix_file_name");
        char *u = gunix ? gunix(path) : NULL; if (u) { strncpy(p8, u, sizeof p8 - 1); HeapFree(GetProcessHeap(), 0, u); } else return;
    } else { utf8(path, p8, sizeof p8); for (char *c = p8; *c; c++) if (*c == '\\') *c = '/'; }
    int o = snprintf(out, cap, on_wine ? "file://" : "file:///");
    for (unsigned char *c = (unsigned char *)p8; *c && o < cap - 4; c++)
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("-_.~/:", *c)) out[o++] = *c; else o += snprintf(out + o, cap - o, "%%%02X", *c);
    out[o] = 0;
}

/* ================= SMTC ================= */
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs SmtcHandler;
#define SMTC_VTBL __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgsVtbl
typedef struct { SmtcHandler iface; LONG ref; } Handler;
static ISystemMediaTransportControls *smtc; static ISystemMediaTransportControlsDisplayUpdater *du; static IMusicDisplayProperties *mp; static IMusicDisplayProperties2 *mp2;
static EventRegistrationToken smtc_tok; static Handler hnd;
static HRESULT STDMETHODCALLTYPE H_QI(SmtcHandler *i, REFIID r, void **o)
{ if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_IAgileObject) || IsEqualIID(r, &IID___FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs))
  { *o = i; InterlockedIncrement(&((Handler *)i)->ref); return S_OK; } *o = NULL; return E_NOINTERFACE; }
static ULONG STDMETHODCALLTYPE H_AddRef(SmtcHandler *i) { return InterlockedIncrement(&((Handler *)i)->ref); }
static ULONG STDMETHODCALLTYPE H_Release(SmtcHandler *i) { return InterlockedDecrement(&((Handler *)i)->ref); }   /* static object */
static HRESULT STDMETHODCALLTYPE H_Invoke(SmtcHandler *i, ISystemMediaTransportControls *s, ISystemMediaTransportControlsButtonPressedEventArgs *a)
{   /* may run on a thread-pool thread: only PostMessage */
    SystemMediaTransportControlsButton b; if (FAILED(ISystemMediaTransportControlsButtonPressedEventArgs_get_Button(a, &b))) return S_OK;
    int id = b == SystemMediaTransportControlsButton_Play ? CMD_PLAY : b == SystemMediaTransportControlsButton_Pause ? CMD_PAUSE : b == SystemMediaTransportControlsButton_Stop ? CMD_STOP
           : b == SystemMediaTransportControlsButton_Next ? CMD_NEXT : b == SystemMediaTransportControlsButton_Previous ? CMD_PREV : 0;
    logf_("SMTC button %d -> command %d", (int)b, id); if (id) PostMessageW(plug.hwndParent, WM_COMMAND, id, 0); return S_OK; }
static SMTC_VTBL hvtbl = { H_QI, H_AddRef, H_Release, H_Invoke };

static HSTRING hs(const wchar_t *w) { HSTRING h = NULL; WindowsCreateString(w, (UINT32)wcslen(w), &h); return h; }
static void smtc_init(void)
{
    RoInitialize(RO_INIT_MULTITHREADED);            /* S_FALSE / RPC_E_CHANGED_MODE are fine: COM is already up on this thread */
    HSTRING cls = hs(L"Windows.Media.SystemMediaTransportControls"); ISystemMediaTransportControlsInterop *io = NULL;
    HRESULT hr = RoGetActivationFactory(cls, &IID_ISystemMediaTransportControlsInterop, (void **)&io); WindowsDeleteString(cls);
    logf_("SMTC factory hr=%#lx", hr); if (FAILED(hr) || !io) return;
    hr = ISystemMediaTransportControlsInterop_GetForWindow(io, plug.hwndParent, &IID_ISystemMediaTransportControls, (void **)&smtc);
    ISystemMediaTransportControlsInterop_Release(io); logf_("SMTC GetForWindow hr=%#lx smtc=%p", hr, smtc); if (FAILED(hr) || !smtc) { smtc = NULL; return; }
    ISystemMediaTransportControls_put_IsEnabled(smtc, TRUE);
    ISystemMediaTransportControls_put_IsPlayEnabled(smtc, TRUE); ISystemMediaTransportControls_put_IsPauseEnabled(smtc, TRUE);
    ISystemMediaTransportControls_put_IsStopEnabled(smtc, TRUE); ISystemMediaTransportControls_put_IsNextEnabled(smtc, TRUE);
    ISystemMediaTransportControls_put_IsPreviousEnabled(smtc, TRUE);
    hnd.iface.lpVtbl = &hvtbl; hnd.ref = 1;
    hr = ISystemMediaTransportControls_add_ButtonPressed(smtc, &hnd.iface, &smtc_tok); logf_("SMTC add_ButtonPressed hr=%#lx", hr);
    if (SUCCEEDED(ISystemMediaTransportControls_get_DisplayUpdater(smtc, &du)) && du) {
        ISystemMediaTransportControlsDisplayUpdater_put_Type(du, MediaPlaybackType_Music);
        if (SUCCEEDED(ISystemMediaTransportControlsDisplayUpdater_get_MusicProperties(du, &mp)) && mp)
            IMusicDisplayProperties_QueryInterface(mp, &IID_IMusicDisplayProperties2, (void **)&mp2);
    }
    logf_("SMTC ready du=%p mp=%p mp2=%p", du, mp, mp2);
}
static void smtc_status(int play)
{
    if (!smtc) return;
    ISystemMediaTransportControls_put_PlaybackStatus(smtc, play == 1 ? MediaPlaybackStatus_Playing : play == 3 ? MediaPlaybackStatus_Paused : MediaPlaybackStatus_Stopped);
}
static void smtc_meta(const wchar_t *title, const wchar_t *artist, const wchar_t *album)
{
    if (!du || !mp) return;
    HSTRING t = hs(title), a = hs(artist); IMusicDisplayProperties_put_Title(mp, t); IMusicDisplayProperties_put_Artist(mp, a);
    if (mp2) { HSTRING b = hs(album); IMusicDisplayProperties2_put_AlbumTitle(mp2, b); WindowsDeleteString(b); }
    WindowsDeleteString(t); WindowsDeleteString(a); ISystemMediaTransportControlsDisplayUpdater_Update(du);
}
static void smtc_quit(void)
{
    if (smtc) { ISystemMediaTransportControls_remove_ButtonPressed(smtc, smtc_tok); ISystemMediaTransportControls_put_IsEnabled(smtc, FALSE); }
    if (mp2) IMusicDisplayProperties2_Release(mp2); if (mp) IMusicDisplayProperties_Release(mp);
    if (du) ISystemMediaTransportControlsDisplayUpdater_Release(du); if (smtc) ISystemMediaTransportControls_Release(smtc);
    smtc = NULL; du = NULL; mp = NULL; mp2 = NULL;
}

/* ================= MPRIS bridge link ================= */
static SOCKET lsock = INVALID_SOCKET, csock = INVALID_SOCKET; static int lport; static char token[40]; static char rbuf[4096]; static int rlen, authed;
static DWORD bridge_started, bridge_retry_at; static int bridge_tries;

static void launch_bridge(void)
{
    char *(*gunix)(LPCWSTR) = (void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "wine_get_unix_file_name");
    wchar_t script[MAX_PATH]; swprintf(script, MAX_PATH, L"%ls\\gen_mpris_bridge.py", dir);
    char *u = gunix ? gunix(script) : NULL; if (!u) { logf_("cannot resolve unix path of bridge script"); return; }
    wchar_t cmd[1400], u16[1024], py[260]; MultiByteToWideChar(CP_UTF8, 0, u, -1, u16, 1024); MultiByteToWideChar(CP_UTF8, 0, cfg_python, -1, py, 260); HeapFree(GetProcessHeap(), 0, u);
    wchar_t sysdir[MAX_PATH]; GetSystemDirectoryW(sysdir, MAX_PATH); wchar_t tk[40]; MultiByteToWideChar(CP_UTF8, 0, token, -1, tk, 40);
    swprintf(cmd, 1400, L"\"%ls\\start.exe\" /unix %ls \"%ls\" %d %ls", sysdir, py, u16, lport, tk);
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    logf_("launch bridge ok=%d err=%lu cmd=%ls", ok, ok ? 0 : GetLastError(), cmd); if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    bridge_started = GetTickCount(); bridge_tries++;
}
static void mpris_init(void)
{
    WSADATA wd; if (WSAStartup(MAKEWORD(2, 2), &wd)) return;
    unsigned r[3]; for (int i = 0; i < 3; i++) rand_s(&r[i]); snprintf(token, sizeof token, "%08x%08x%08x", r[0], r[1], r[2]);
    lsock = socket(AF_INET, SOCK_STREAM, 0); struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (lsock == INVALID_SOCKET || bind(lsock, (struct sockaddr *)&a, sizeof a) || listen(lsock, 1)) { logf_("listen failed %d", WSAGetLastError()); return; }
    int l = sizeof a; getsockname(lsock, (struct sockaddr *)&a, &l); lport = ntohs(a.sin_port); u_long nb = 1; ioctlsocket(lsock, FIONBIO, &nb);
    logf_("listening on 127.0.0.1:%d", lport); launch_bridge();
}
static void bridge_drop(void) { if (csock != INVALID_SOCKET) closesocket(csock); csock = INVALID_SOCKET; authed = 0; rlen = 0; sent_tick = 0; dirty = meta_dirty = 1; }
static void bridge_send(const char *line) { if (csock != INVALID_SOCKET && authed && send(csock, line, (int)strlen(line), 0) < 0) bridge_drop(); }

static void do_cmd(char *arg)
{
    char *sp = strchr(arg, '\t'); if (sp) *sp++ = 0; long long n = sp ? _atoi64(sp) : 0; logf_("bridge command %s %lld", arg, n);
    if (!strcmp(arg, "play")) PostMessageW(plug.hwndParent, WM_COMMAND, ipc(0, IPC_ISPLAYING) == 3 ? CMD_PAUSE : CMD_PLAY, 0);
    else if (!strcmp(arg, "pause")) { if (ipc(0, IPC_ISPLAYING) == 1) PostMessageW(plug.hwndParent, WM_COMMAND, CMD_PAUSE, 0); }
    else if (!strcmp(arg, "playpause")) PostMessageW(plug.hwndParent, WM_COMMAND, ipc(0, IPC_ISPLAYING) ? CMD_PAUSE : CMD_PLAY, 0);
    else if (!strcmp(arg, "stop")) PostMessageW(plug.hwndParent, WM_COMMAND, CMD_STOP, 0);
    else if (!strcmp(arg, "next")) PostMessageW(plug.hwndParent, WM_COMMAND, CMD_NEXT, 0);
    else if (!strcmp(arg, "prev")) PostMessageW(plug.hwndParent, WM_COMMAND, CMD_PREV, 0);
    else if (!strcmp(arg, "seek")) { long long ms = (long long)(int)ipc(0, IPC_GETOUTPUTTIME) + n / 1000; ipc((WPARAM)(ms < 0 ? 0 : ms), IPC_JUMPTOTIME); }
    else if (!strcmp(arg, "setpos")) ipc((WPARAM)(n < 0 ? 0 : n / 1000), IPC_JUMPTOTIME);
    else if (!strcmp(arg, "vol")) ipc((WPARAM)(n < 0 ? 0 : n > 1000 ? 255 : n * 255 / 1000), IPC_SETVOLUME);
    else if (!strcmp(arg, "shuffle")) ipc((WPARAM)(n != 0), IPC_SET_SHUFFLE);
    else if (!strcmp(arg, "repeat")) ipc((WPARAM)(n != 0), IPC_SET_REPEAT);
    else if (!strcmp(arg, "raise")) { ShowWindow(plug.hwndParent, SW_SHOW); SetForegroundWindow(plug.hwndParent); }
    else if (!strcmp(arg, "quit")) PostMessageW(plug.hwndParent, WM_CLOSE, 0, 0);
    dirty = 1;
}
static void mpris_poll_socket(void)
{
    if (lsock == INVALID_SOCKET) return;
    if (csock == INVALID_SOCKET) {
        SOCKET c = accept(lsock, NULL, NULL);
        if (c != INVALID_SOCKET) { csock = c; u_long nb = 1; ioctlsocket(csock, FIONBIO, &nb); authed = 0; rlen = 0; logf_("bridge connected"); }
        else if (GetTickCount() - bridge_started > 8000 && bridge_tries < 5 && GetTickCount() >= bridge_retry_at) { bridge_retry_at = GetTickCount() + 5000; launch_bridge(); }
        return;
    }
    int n = recv(csock, rbuf + rlen, (int)sizeof rbuf - rlen - 1, 0);
    if (n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) { logf_("bridge disconnected"); bridge_drop(); bridge_started = GetTickCount(); bridge_tries = 0; return; }
    if (n > 0) rlen += n; rbuf[rlen] = 0; char *nl;
    while ((nl = strchr(rbuf, '\n'))) {
        *nl = 0; char *line = rbuf;
        if (!authed) { if (line[0] == 'H' && line[1] == '\t' && !strcmp(line + 2, token)) { authed = 1; bridge_tries = 0; logf_("bridge authenticated"); } else { logf_("bad token, dropping"); bridge_drop(); return; } }
        else if (line[0] == 'C' && line[1] == '\t') do_cmd(line + 2);
        int used = (int)(nl - rbuf) + 1; memmove(rbuf, rbuf + used, rlen - used + 1); rlen -= used;
    }
    if (rlen >= (int)sizeof rbuf - 1) bridge_drop();
}

/* ================= poll loop ================= */
static UINT_PTR timer;
static void send_state_and_meta(void)
{
    wchar_t artist[256], title[512]; split_title(cur.title, artist, title, 256);
    char a8[600], t8[1100], u8[1200], ea[1300], et[2300], eu[2500], line[8000];
    if (meta_dirty) {
        utf8(artist, a8, sizeof a8); utf8(cur.title[0] ? title : L"", t8, sizeof t8); file_uri(cur.file, u8, sizeof u8); esc(a8, ea, sizeof ea); esc(t8, et, sizeof et); esc(u8, eu, sizeof eu);
        snprintf(line, sizeof line, "M\t%s\t%s\t\t%s\t%d\n", et, ea, eu, cur.title[0] || cur.file[0] ? track_serial : 0);   /* WACUP's title string has no album */
        bridge_send(line);
    }
    snprintf(line, sizeof line, "S\t%s\t%lld\t%lld\t%d\t%d\t%d\t%d\t%d\n", status_str(cur.play), cur.pos_us, cur.len_us, cur.vol, cur.shuffle, cur.repeat, cur.can_prev, cur.can_next);
    bridge_send(line);
}
static VOID CALLBACK tick(HWND h, UINT m, UINT_PTR id, DWORD t)
{
    if (!plug.hwndParent || !IsWindow(plug.hwndParent)) return;
    if (cfg_mpris && on_wine) mpris_poll_socket();
    State n; read_state(&n);
    int newtrack = wcscmp(n.file, cur.file) || wcscmp(n.title, cur.title) || n.listpos != cur.listpos;
    if (newtrack) { track_serial++; meta_dirty = 1; dirty = 1; }
    if (n.play != cur.play || n.len_us != cur.len_us || n.vol != cur.vol || n.shuffle != cur.shuffle || n.repeat != cur.repeat || n.can_prev != cur.can_prev || n.can_next != cur.can_next) dirty = 1;
    long long exp = sent.pos_us + (sent.play == 1 ? (long long)(GetTickCount() - sent_tick) * 1000 : 0);
    if (llabs(n.pos_us - exp) > 1500000 || (GetTickCount() - sent_tick) > 5000) dirty = 1;     /* seek, or periodic resync */
    int smtc_changed = newtrack || n.play != cur.play; cur = n;
    if (smtc && smtc_changed) { wchar_t artist[256], title[512]; split_title(cur.title, artist, title, 256); smtc_status(cur.play); if (newtrack) smtc_meta(cur.title[0] ? title : L"", artist, L""); }
    if (dirty && csock != INVALID_SOCKET && authed) { send_state_and_meta(); sent = cur; sent_tick = GetTickCount(); dirty = meta_dirty = 0; }
}

/* ================= Configure dialog ================= */
#define ID_MPRIS 101
#define ID_SMTC 102
static HWND cfg_wnd, cfg_m, cfg_s; static int cfg_done;
static LRESULT CALLBACK cfgproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_COMMAND && LOWORD(w) == IDOK) {
        cfg_mpris = SendMessageW(cfg_m, BM_GETCHECK, 0, 0) == BST_CHECKED; cfg_smtc = SendMessageW(cfg_s, BM_GETCHECK, 0, 0) == BST_CHECKED;
        WritePrivateProfileStringW(L"gen_mpris", L"mpris", cfg_mpris ? L"1" : L"0", inipath); WritePrivateProfileStringW(L"gen_mpris", L"smtc", cfg_smtc ? L"1" : L"0", inipath);
        cfg_done = 1; DestroyWindow(h); return 0; }
    if ((m == WM_COMMAND && LOWORD(w) == IDCANCEL) || m == WM_CLOSE) { cfg_done = 1; DestroyWindow(h); return 0; }
    return DefWindowProcW(h, m, w, l);
}
static HWND mk(const wchar_t *cls, const wchar_t *txt, DWORD st, int x, int y, int w, int h, HWND par, int id)
{ HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | st, x, y, w, h, par, (HMENU)(UINT_PTR)id, GetModuleHandleW(NULL), NULL);
  SendMessageW(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE); return c; }
static void config(void)
{
    if (cfg_wnd) { SetForegroundWindow(cfg_wnd); return; }
    static int reg; static const wchar_t *CLS = L"gen_mpris_cfg";
    if (!reg) { WNDCLASSW wc = {0}; wc.lpfnWndProc = cfgproc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = CLS; wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); RegisterClassW(&wc); reg = 1; }
    HWND owner = (plug.hwndParent && IsWindow(plug.hwndParent)) ? plug.hwndParent : NULL; int W = 420, H = 230, sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    cfg_wnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, CLS, L"gen_mpris", WS_POPUP | WS_CAPTION | WS_SYSMENU, (sx - W) / 2, (sy - H) / 2, W, H, owner, NULL, GetModuleHandleW(NULL), NULL);
    mk(L"STATIC", L"Shows WACUP in the desktop's media controls. Changes apply after restarting WACUP.", SS_LEFT, 12, 10, 390, 32, cfg_wnd, 0);
    cfg_m = mk(L"BUTTON", on_wine ? L"MPRIS (Linux media keys, applets, playerctl) - needs python3 + PyGObject" : L"MPRIS (only used under Wine)", BS_AUTOCHECKBOX | WS_TABSTOP, 12, 52, 390, 22, cfg_wnd, ID_MPRIS);
    cfg_s = mk(L"BUTTON", L"Windows System Media Transport Controls (SMTC)", BS_AUTOCHECKBOX | WS_TABSTOP, 12, 80, 390, 22, cfg_wnd, ID_SMTC);
    SendMessageW(cfg_m, BM_SETCHECK, cfg_mpris ? BST_CHECKED : BST_UNCHECKED, 0); SendMessageW(cfg_s, BM_SETCHECK, cfg_smtc ? BST_CHECKED : BST_UNCHECKED, 0);
    mk(L"STATIC", L"Other options (python path, log) are in gen_mpris.ini next to the plugin.", SS_LEFT, 12, 112, 390, 32, cfg_wnd, 0);
    mk(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 230, 152, 80, 26, cfg_wnd, IDOK); mk(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 320, 152, 80, 26, cfg_wnd, IDCANCEL);
    ShowWindow(cfg_wnd, SW_SHOW); if (owner) EnableWindow(owner, FALSE); cfg_done = 0; MSG msg;
    while (!cfg_done && GetMessageW(&msg, NULL, 0, 0) > 0) if (!IsDialogMessageW(cfg_wnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    if (owner) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); } cfg_wnd = NULL;
}

/* ================= plugin entry ================= */
static int init(void)
{
    wchar_t path[MAX_PATH]; HMODULE me = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)init, &me);
    GetModuleFileNameW(me, path, MAX_PATH); wcscpy(dir, path); wchar_t *s = wcsrchr(dir, L'\\'); if (s) *s = 0; swprintf(inipath, MAX_PATH, L"%ls\\gen_mpris.ini", dir);
    cfg_mpris = GetPrivateProfileIntW(L"gen_mpris", L"mpris", 1, inipath); cfg_smtc = GetPrivateProfileIntW(L"gen_mpris", L"smtc", 1, inipath); cfg_log = GetPrivateProfileIntW(L"gen_mpris", L"log", 0, inipath);
    wchar_t py[260]; GetPrivateProfileStringW(L"gen_mpris", L"python", L"/usr/bin/python3", py, 260, inipath); WideCharToMultiByte(CP_UTF8, 0, py, -1, cfg_python, sizeof cfg_python, NULL, NULL);
    on_wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != NULL;
    if (cfg_log) { wchar_t lp[MAX_PATH]; swprintf(lp, MAX_PATH, L"%ls\\gen_mpris.log", dir); lg = _wfopen(lp, L"w"); }
    logf_("gen_mpris init wine=%d mpris=%d smtc=%d hwnd=%p", on_wine, cfg_mpris, cfg_smtc, plug.hwndParent);
    if (cfg_smtc) smtc_init();
    if (cfg_mpris && on_wine) mpris_init();
    timer = SetTimer(NULL, 0, 250, tick); return 0;
}
static void quit(void)
{
    if (timer) KillTimer(NULL, timer); timer = 0; smtc_quit(); bridge_drop();
    if (lsock != INVALID_SOCKET) closesocket(lsock); lsock = INVALID_SOCKET; if (lg) fclose(lg); lg = NULL;
}
static winampGeneralPurposePlugin plug = { 0x10, "gen_mpris (MPRIS / SMTC media controls)", init, config, quit, NULL, NULL };
__declspec(dllexport) winampGeneralPurposePlugin *winampGetGeneralPurposePlugin(void) { return &plug; }
__declspec(dllexport) int winampUninstallPlugin(HINSTANCE h, HWND p, int a) { return 0; }
