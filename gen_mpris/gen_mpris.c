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
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "../common/wacup_plugin.h"

#define INI_SECTION      L"gen_mpris"
#define POLL_INTERVAL_MS 250

static winampGeneralPurposePlugin plugin;

/* ---- Winamp / WACUP IPC ---- */

#define WM_WA_IPC             WM_USER
#define IPC_ISPLAYING         104
#define IPC_GETOUTPUTTIME     105
#define IPC_JUMPTOTIME        106
#define IPC_SETVOLUME         122
#define IPC_GETLISTLENGTH     124
#define IPC_GETLISTPOS        125
#define IPC_GETPLAYLISTTITLEW 213
#define IPC_GETPLAYLISTFILEW  214
#define IPC_GET_SHUFFLE       250
#define IPC_GET_REPEAT        251
#define IPC_SET_SHUFFLE       252
#define IPC_SET_REPEAT        253

#define CMD_PREV  40044
#define CMD_PLAY  40045
#define CMD_PAUSE 40046
#define CMD_STOP  40047
#define CMD_NEXT  40048

#define PLAYBACK_PLAYING 1
#define PLAYBACK_PAUSED  3

static LRESULT wacup_ipc(WPARAM wparam, LPARAM ipc_message)
{
    return SendMessageW(plugin.hwndParent, WM_WA_IPC, wparam, ipc_message);
}

static void wacup_command(int command_id)
{
    PostMessageW(plugin.hwndParent, WM_COMMAND, command_id, 0);
}

/* ---- settings and logging ---- */

static int mpris_enabled = 1;
static int smtc_enabled = 1;
static int logging;
static int on_wine;
static char python_path[260] = "/usr/bin/python3";
static wchar_t plugin_dir[MAX_PATH];
static wchar_t ini_path[MAX_PATH];
static FILE *log_file;

static void log_printf(const char *format, ...)
{
    if (!log_file) return;

    va_list args;
    va_start(args, format);
    vfprintf(log_file, format, args);
    va_end(args);
    fputc('\n', log_file);
    fflush(log_file);
}

static void load_settings(void)
{
    get_plugin_dir((const void *)load_settings, plugin_dir, MAX_PATH);
    swprintf(ini_path, MAX_PATH, L"%ls\\gen_mpris.ini", plugin_dir);

    mpris_enabled = GetPrivateProfileIntW(INI_SECTION, L"mpris", 1, ini_path);
    smtc_enabled = GetPrivateProfileIntW(INI_SECTION, L"smtc", 1, ini_path);
    logging = GetPrivateProfileIntW(INI_SECTION, L"log", 0, ini_path);

    wchar_t python[260];
    GetPrivateProfileStringW(INI_SECTION, L"python", L"/usr/bin/python3", python, 260, ini_path);
    WideCharToMultiByte(CP_UTF8, 0, python, -1, python_path, sizeof python_path, NULL, NULL);

    on_wine = running_under_wine();
}

/* ---- player state, read from WACUP ---- */

typedef struct {
    int play_state; /* 1 = playing, 3 = paused, 0 = stopped */
    long long position_us;
    long long length_us;
    int volume_permille; /* 0..1000 */
    int shuffle;
    int repeat; /* MPRIS loop status: 0 = none, 2 = playlist */
    int can_prev;
    int can_next;
    int playlist_pos;
    wchar_t file[MAX_PATH];
    wchar_t title[512];
} PlayerState;

static PlayerState current;
static PlayerState last_sent;
static DWORD last_sent_tick;
static int state_dirty = 1;
static int metadata_dirty = 1;
static int track_serial;

static const char *play_state_name(int play_state)
{
    switch (play_state) {
    case PLAYBACK_PLAYING: return "Playing";
    case PLAYBACK_PAUSED: return "Paused";
    default: return "Stopped";
    }
}

static int volume_to_permille(int winamp_volume)
{
    if (winamp_volume < 0) return 0;
    if (winamp_volume > 255) return 1000;
    return winamp_volume * 1000 / 255;
}

static void copy_wacup_string(wchar_t *dest, size_t capacity, const wchar_t *source)
{
    if (source && !IsBadReadPtr(source, sizeof(wchar_t))) wcsncpy(dest, source, capacity - 1);
}

static void read_player_state(PlayerState *s)
{
    memset(s, 0, sizeof *s);

    s->play_state = (int)wacup_ipc(0, IPC_ISPLAYING);

    int position_ms = (int)wacup_ipc(0, IPC_GETOUTPUTTIME);
    int length_s = (int)wacup_ipc(1, IPC_GETOUTPUTTIME);
    s->position_us = position_ms > 0 ? (long long)position_ms * 1000 : 0;
    s->length_us = length_s > 0 ? (long long)length_s * 1000000 : 0;

    s->volume_permille = volume_to_permille((int)wacup_ipc((WPARAM)-666, IPC_SETVOLUME)); /* -666 = query */
    s->shuffle = wacup_ipc(0, IPC_GET_SHUFFLE) ? 1 : 0;
    s->repeat = wacup_ipc(0, IPC_GET_REPEAT) ? 2 : 0;

    int playlist_length = (int)wacup_ipc(0, IPC_GETLISTLENGTH);
    s->playlist_pos = (int)wacup_ipc(0, IPC_GETLISTPOS);
    s->can_prev = playlist_length > 0 && (s->playlist_pos > 0 || s->repeat);
    s->can_next = playlist_length > 0 && (s->playlist_pos < playlist_length - 1 || s->repeat);

    if (playlist_length > 0 && s->playlist_pos >= 0 && s->playlist_pos < playlist_length) {
        copy_wacup_string(s->file, MAX_PATH, (const wchar_t *)wacup_ipc(s->playlist_pos, IPC_GETPLAYLISTFILEW));
        copy_wacup_string(s->title, 512, (const wchar_t *)wacup_ipc(s->playlist_pos, IPC_GETPLAYLISTTITLEW));
    }
}

/* ---- text helpers ---- */

static void to_utf8(const wchar_t *wide, char *out, int capacity)
{
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, capacity, NULL, NULL) <= 0) out[0] = 0;
}

/* Escapes a field for the tab-separated, newline-terminated bridge protocol. */
static void escape_field(const char *in, char *out, int capacity)
{
    int o = 0;
    for (; *in && o < capacity - 3; in++) {
        switch (*in) {
        case '\t':
            out[o++] = '\\';
            out[o++] = 't';
            break;
        case '\n':
        case '\r':
            out[o++] = '\\';
            out[o++] = 'n';
            break;
        case '\\':
            out[o++] = '\\';
            out[o++] = '\\';
            break;
        default: out[o++] = *in;
        }
    }
    out[o] = 0;
}

/* "Artist - Title" is WACUP's default title format; split on the first " - ". */
static void split_artist_and_title(const wchar_t *full, wchar_t *artist, int artist_capacity, wchar_t *title,
                                   int title_capacity)
{
    const wchar_t *separator = wcsstr(full, L" - ");
    artist[0] = 0;

    if (separator && separator != full) {
        int artist_length = (int)(separator - full);
        if (artist_length >= artist_capacity) artist_length = artist_capacity - 1;
        wcsncpy(artist, full, artist_length);
        artist[artist_length] = 0;
        full = separator + 3;
    }

    wcsncpy(title, full, title_capacity - 1);
    title[title_capacity - 1] = 0;
}

/* Wine only: the Unix path behind a Windows path. Caller frees the result with HeapFree. */
static char *wine_unix_path(const wchar_t *windows_path)
{
    typedef char *(*get_unix_file_name_fn)(LPCWSTR);
    get_unix_file_name_fn get_unix_file_name =
        (get_unix_file_name_fn)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "wine_get_unix_file_name");
    return get_unix_file_name ? get_unix_file_name(windows_path) : NULL;
}

static int is_uri_safe_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-_.~/:", c);
}

/* file:// URI for a playlist entry (empty string if there is none), with unsafe bytes percent-encoded. */
static void file_uri(const wchar_t *path, char *out, int capacity)
{
    char path8[1024] = "";
    out[0] = 0;
    if (!path[0]) return;

    if (wcsstr(path, L"://")) { /* already a URL (stream) */
        to_utf8(path, out, capacity);
        return;
    }

    if (on_wine) {
        char *unix_path = wine_unix_path(path);
        if (!unix_path) return;
        strncpy(path8, unix_path, sizeof path8 - 1);
        HeapFree(GetProcessHeap(), 0, unix_path);
    } else {
        to_utf8(path, path8, sizeof path8);
        for (char *c = path8; *c; c++) {
            if (*c == '\\') *c = '/';
        }
    }

    int o = snprintf(out, capacity, on_wine ? "file://" : "file:///");
    for (unsigned char *c = (unsigned char *)path8; *c && o < capacity - 4; c++) {
        if (is_uri_safe_char(*c))
            out[o++] = *c;
        else
            o += snprintf(out + o, capacity - o, "%%%02X", *c);
    }
    out[o] = 0;
}

/* ================= SMTC (Windows System Media Transport Controls) ================= */

#define SMTC_BUTTON_HANDLER                                                                                            \
    __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs
#define SMTC_BUTTON_HANDLER_VTBL                                                                                       \
    __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgsVtbl
#define SMTC_BUTTON_HANDLER_IID                                                                                        \
    IID___FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs

typedef SMTC_BUTTON_HANDLER SmtcButtonHandler;
typedef struct {
    SmtcButtonHandler iface;
    LONG ref;
} StaticButtonHandler;

static ISystemMediaTransportControls *smtc;
static ISystemMediaTransportControlsDisplayUpdater *display_updater;
static IMusicDisplayProperties *music_props;
static IMusicDisplayProperties2 *music_props2;
static EventRegistrationToken button_token;
static StaticButtonHandler button_handler;

static HRESULT STDMETHODCALLTYPE handler_query_interface(SmtcButtonHandler *self, REFIID iid, void **out)
{
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IAgileObject) ||
        IsEqualIID(iid, &SMTC_BUTTON_HANDLER_IID)) {
        *out = self;
        InterlockedIncrement(&((StaticButtonHandler *)self)->ref);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE handler_add_ref(SmtcButtonHandler *self)
{
    return InterlockedIncrement(&((StaticButtonHandler *)self)->ref);
}

static ULONG STDMETHODCALLTYPE handler_release(SmtcButtonHandler *self) /* static object: never freed */
{
    return InterlockedDecrement(&((StaticButtonHandler *)self)->ref);
}

static int command_for_smtc_button(SystemMediaTransportControlsButton button)
{
    switch (button) {
    case SystemMediaTransportControlsButton_Play: return CMD_PLAY;
    case SystemMediaTransportControlsButton_Pause: return CMD_PAUSE;
    case SystemMediaTransportControlsButton_Stop: return CMD_STOP;
    case SystemMediaTransportControlsButton_Next: return CMD_NEXT;
    case SystemMediaTransportControlsButton_Previous: return CMD_PREV;
    default: return 0;
    }
}

/* May run on a thread-pool thread: only PostMessage from here. */
static HRESULT STDMETHODCALLTYPE handler_invoke(SmtcButtonHandler *self, ISystemMediaTransportControls *sender,
                                                ISystemMediaTransportControlsButtonPressedEventArgs *args)
{
    SystemMediaTransportControlsButton button;
    if (FAILED(ISystemMediaTransportControlsButtonPressedEventArgs_get_Button(args, &button))) return S_OK;

    int command_id = command_for_smtc_button(button);
    log_printf("SMTC button %d -> command %d", (int)button, command_id);
    if (command_id) wacup_command(command_id);
    return S_OK;
}

static SMTC_BUTTON_HANDLER_VTBL button_handler_vtbl = {handler_query_interface, handler_add_ref, handler_release,
                                                       handler_invoke};

static HSTRING make_hstring(const wchar_t *text)
{
    HSTRING hstring = NULL;
    WindowsCreateString(text, (UINT32)wcslen(text), &hstring);
    return hstring;
}

static ISystemMediaTransportControls *get_smtc_for_wacup_window(void)
{
    ISystemMediaTransportControlsInterop *interop = NULL;
    ISystemMediaTransportControls *controls = NULL;

    HSTRING class_name = make_hstring(L"Windows.Media.SystemMediaTransportControls");
    HRESULT hr = RoGetActivationFactory(class_name, &IID_ISystemMediaTransportControlsInterop, (void **)&interop);
    WindowsDeleteString(class_name);
    log_printf("SMTC factory hr=%#lx", hr);
    if (FAILED(hr) || !interop) return NULL;

    hr = ISystemMediaTransportControlsInterop_GetForWindow(interop, plugin.hwndParent,
                                                           &IID_ISystemMediaTransportControls, (void **)&controls);
    ISystemMediaTransportControlsInterop_Release(interop);
    log_printf("SMTC GetForWindow hr=%#lx smtc=%p", hr, controls);
    return SUCCEEDED(hr) ? controls : NULL;
}

static void smtc_enable_buttons(void)
{
    ISystemMediaTransportControls_put_IsEnabled(smtc, TRUE);
    ISystemMediaTransportControls_put_IsPlayEnabled(smtc, TRUE);
    ISystemMediaTransportControls_put_IsPauseEnabled(smtc, TRUE);
    ISystemMediaTransportControls_put_IsStopEnabled(smtc, TRUE);
    ISystemMediaTransportControls_put_IsNextEnabled(smtc, TRUE);
    ISystemMediaTransportControls_put_IsPreviousEnabled(smtc, TRUE);

    button_handler.iface.lpVtbl = &button_handler_vtbl;
    button_handler.ref = 1;
    HRESULT hr = ISystemMediaTransportControls_add_ButtonPressed(smtc, &button_handler.iface, &button_token);
    log_printf("SMTC add_ButtonPressed hr=%#lx", hr);
}

static void smtc_get_music_properties(void)
{
    if (FAILED(ISystemMediaTransportControls_get_DisplayUpdater(smtc, &display_updater)) || !display_updater) return;

    ISystemMediaTransportControlsDisplayUpdater_put_Type(display_updater, MediaPlaybackType_Music);
    if (SUCCEEDED(ISystemMediaTransportControlsDisplayUpdater_get_MusicProperties(display_updater, &music_props)) &&
        music_props) {
        IMusicDisplayProperties_QueryInterface(music_props, &IID_IMusicDisplayProperties2, (void **)&music_props2);
    }
}

static void smtc_init(void)
{
    RoInitialize(RO_INIT_MULTITHREADED); /* S_FALSE / RPC_E_CHANGED_MODE are fine: COM is already up on this thread */

    smtc = get_smtc_for_wacup_window();
    if (!smtc) return;

    smtc_enable_buttons();
    smtc_get_music_properties();
    log_printf("SMTC ready du=%p mp=%p mp2=%p", display_updater, music_props, music_props2);
}

static void smtc_set_status(int play_state)
{
    if (!smtc) return;

    MediaPlaybackStatus status = MediaPlaybackStatus_Stopped;
    if (play_state == PLAYBACK_PLAYING)
        status = MediaPlaybackStatus_Playing;
    else if (play_state == PLAYBACK_PAUSED)
        status = MediaPlaybackStatus_Paused;
    ISystemMediaTransportControls_put_PlaybackStatus(smtc, status);
}

static void smtc_set_metadata(const wchar_t *title, const wchar_t *artist, const wchar_t *album)
{
    if (!display_updater || !music_props) return;

    HSTRING title_h = make_hstring(title);
    HSTRING artist_h = make_hstring(artist);
    IMusicDisplayProperties_put_Title(music_props, title_h);
    IMusicDisplayProperties_put_Artist(music_props, artist_h);
    WindowsDeleteString(title_h);
    WindowsDeleteString(artist_h);

    if (music_props2) {
        HSTRING album_h = make_hstring(album);
        IMusicDisplayProperties2_put_AlbumTitle(music_props2, album_h);
        WindowsDeleteString(album_h);
    }
    ISystemMediaTransportControlsDisplayUpdater_Update(display_updater);
}

static void smtc_quit(void)
{
    if (smtc) {
        ISystemMediaTransportControls_remove_ButtonPressed(smtc, button_token);
        ISystemMediaTransportControls_put_IsEnabled(smtc, FALSE);
    }
    if (music_props2) IMusicDisplayProperties2_Release(music_props2);
    if (music_props) IMusicDisplayProperties_Release(music_props);
    if (display_updater) ISystemMediaTransportControlsDisplayUpdater_Release(display_updater);
    if (smtc) ISystemMediaTransportControls_Release(smtc);

    smtc = NULL;
    display_updater = NULL;
    music_props = NULL;
    music_props2 = NULL;
}

/* ================= MPRIS bridge link ================= */

#define BRIDGE_START_TIMEOUT_MS   8000
#define BRIDGE_RETRY_INTERVAL_MS  5000
#define BRIDGE_MAX_START_ATTEMPTS 5

static SOCKET listen_socket = INVALID_SOCKET;
static SOCKET bridge_socket = INVALID_SOCKET;
static int listen_port;
static char auth_token[40];
static int bridge_authenticated;

static char receive_buffer[4096];
static int receive_length;

static DWORD bridge_started_tick;
static DWORD bridge_retry_at_tick;
static int bridge_start_attempts;

static void set_nonblocking(SOCKET s)
{
    u_long enable = 1;
    ioctlsocket(s, FIONBIO, &enable);
}

/* Starts gen_mpris_bridge.py as a Linux process: `start.exe /unix python3 script port token`. */
static void launch_bridge(void)
{
    wchar_t script[MAX_PATH];
    swprintf(script, MAX_PATH, L"%ls\\gen_mpris_bridge.py", plugin_dir);
    char *script_unix = wine_unix_path(script);
    if (!script_unix) {
        log_printf("cannot resolve unix path of bridge script");
        return;
    }

    wchar_t script_w[1024], python_w[260], token_w[40], system_dir[MAX_PATH], command[1400];
    MultiByteToWideChar(CP_UTF8, 0, script_unix, -1, script_w, 1024);
    MultiByteToWideChar(CP_UTF8, 0, python_path, -1, python_w, 260);
    MultiByteToWideChar(CP_UTF8, 0, auth_token, -1, token_w, 40);
    HeapFree(GetProcessHeap(), 0, script_unix);
    GetSystemDirectoryW(system_dir, MAX_PATH);
    swprintf(command, 1400, L"\"%ls\\start.exe\" /unix %ls \"%ls\" %d %ls", system_dir, python_w, script_w, listen_port,
             token_w);

    STARTUPINFOW startup = {sizeof startup};
    PROCESS_INFORMATION process;
    BOOL ok = CreateProcessW(NULL, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process);
    log_printf("launch bridge ok=%d err=%lu cmd=%ls", ok, ok ? 0 : GetLastError(), command);
    if (ok) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }

    bridge_started_tick = GetTickCount();
    bridge_start_attempts++;
}

static void make_auth_token(void)
{
    unsigned random_words[3];
    for (int i = 0; i < 3; i++)
        rand_s(&random_words[i]);
    snprintf(auth_token, sizeof auth_token, "%08x%08x%08x", random_words[0], random_words[1], random_words[2]);
}

static void mpris_init(void)
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return;
    make_auth_token();

    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* port 0: the OS picks a free one */

    listen_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_socket == INVALID_SOCKET || bind(listen_socket, (struct sockaddr *)&address, sizeof address) ||
        listen(listen_socket, 1)) {
        log_printf("listen failed %d", WSAGetLastError());
        return;
    }

    int address_length = sizeof address;
    getsockname(listen_socket, (struct sockaddr *)&address, &address_length);
    listen_port = ntohs(address.sin_port);
    set_nonblocking(listen_socket);

    log_printf("listening on 127.0.0.1:%d", listen_port);
    launch_bridge();
}

static void bridge_drop(void)
{
    if (bridge_socket != INVALID_SOCKET) closesocket(bridge_socket);
    bridge_socket = INVALID_SOCKET;
    bridge_authenticated = 0;
    receive_length = 0;
    last_sent_tick = 0;
    state_dirty = metadata_dirty = 1; /* resend everything when a bridge reconnects */
}

static void bridge_send(const char *line)
{
    if (bridge_socket == INVALID_SOCKET || !bridge_authenticated) return;
    if (send(bridge_socket, line, (int)strlen(line), 0) < 0) bridge_drop();
}

/* ---- commands from the bridge ("C <name>[\t<number>]") ---- */

static void command_play(long long arg)
{
    wacup_command(wacup_ipc(0, IPC_ISPLAYING) == PLAYBACK_PAUSED ? CMD_PAUSE : CMD_PLAY);
}

static void command_pause(long long arg)
{
    if (wacup_ipc(0, IPC_ISPLAYING) == PLAYBACK_PLAYING) wacup_command(CMD_PAUSE);
}

static void command_playpause(long long arg)
{
    wacup_command(wacup_ipc(0, IPC_ISPLAYING) ? CMD_PAUSE : CMD_PLAY);
}

static void command_stop(long long arg)
{
    wacup_command(CMD_STOP);
}
static void command_next(long long arg)
{
    wacup_command(CMD_NEXT);
}
static void command_prev(long long arg)
{
    wacup_command(CMD_PREV);
}

static void command_seek_relative(long long delta_us)
{
    long long target_ms = (long long)(int)wacup_ipc(0, IPC_GETOUTPUTTIME) + delta_us / 1000;
    wacup_ipc((WPARAM)(target_ms < 0 ? 0 : target_ms), IPC_JUMPTOTIME);
}

static void command_seek_absolute(long long position_us)
{
    wacup_ipc((WPARAM)(position_us < 0 ? 0 : position_us / 1000), IPC_JUMPTOTIME);
}

static void command_set_volume(long long permille)
{
    long long winamp_volume = permille < 0 ? 0 : permille > 1000 ? 255 : permille * 255 / 1000;
    wacup_ipc((WPARAM)winamp_volume, IPC_SETVOLUME);
}

static void command_set_shuffle(long long on)
{
    wacup_ipc((WPARAM)(on != 0), IPC_SET_SHUFFLE);
}
static void command_set_repeat(long long on)
{
    wacup_ipc((WPARAM)(on != 0), IPC_SET_REPEAT);
}

static void command_raise(long long arg)
{
    ShowWindow(plugin.hwndParent, SW_SHOW);
    SetForegroundWindow(plugin.hwndParent);
}

static void command_quit(long long arg)
{
    PostMessageW(plugin.hwndParent, WM_CLOSE, 0, 0);
}

typedef struct {
    const char *name;
    void (*run)(long long arg);
} BridgeCommand;

static const BridgeCommand bridge_commands[] = {
    {"play", command_play},           {"pause", command_pause},
    {"playpause", command_playpause}, {"stop", command_stop},
    {"next", command_next},           {"prev", command_prev},
    {"seek", command_seek_relative},  {"setpos", command_seek_absolute},
    {"vol", command_set_volume},      {"shuffle", command_set_shuffle},
    {"repeat", command_set_repeat},   {"raise", command_raise},
    {"quit", command_quit},
};

static void run_bridge_command(char *command_text)
{
    char *tab = strchr(command_text, '\t');
    if (tab) *tab++ = 0;
    long long arg = tab ? _atoi64(tab) : 0;
    log_printf("bridge command %s %lld", command_text, arg);

    for (size_t i = 0; i < sizeof bridge_commands / sizeof bridge_commands[0]; i++) {
        if (!strcmp(command_text, bridge_commands[i].name)) {
            bridge_commands[i].run(arg);
            break;
        }
    }
    state_dirty = 1;
}

/* ---- reading from the bridge ---- */

static int bridge_retry_due(void)
{
    DWORD now = GetTickCount();
    return now - bridge_started_tick > BRIDGE_START_TIMEOUT_MS && bridge_start_attempts < BRIDGE_MAX_START_ATTEMPTS &&
           now >= bridge_retry_at_tick;
}

static void accept_bridge_connection(void)
{
    SOCKET client = accept(listen_socket, NULL, NULL);
    if (client != INVALID_SOCKET) {
        bridge_socket = client;
        set_nonblocking(bridge_socket);
        bridge_authenticated = 0;
        receive_length = 0;
        log_printf("bridge connected");
    } else if (bridge_retry_due()) {
        bridge_retry_at_tick = GetTickCount() + BRIDGE_RETRY_INTERVAL_MS;
        launch_bridge();
    }
}

/* Returns 0 if the bridge went away. */
static int receive_from_bridge(void)
{
    int received =
        recv(bridge_socket, receive_buffer + receive_length, (int)sizeof receive_buffer - receive_length - 1, 0);
    int closed = received == 0 || (received < 0 && WSAGetLastError() != WSAEWOULDBLOCK);
    if (closed) {
        log_printf("bridge disconnected");
        bridge_drop();
        bridge_started_tick = GetTickCount();
        bridge_start_attempts = 0;
        return 0;
    }

    if (received > 0) receive_length += received;
    receive_buffer[receive_length] = 0;
    return 1;
}

/* Returns 0 if the bridge was dropped (bad token). */
static int handle_bridge_line(char *line)
{
    int is_hello = line[0] == 'H' && line[1] == '\t';
    int is_command = line[0] == 'C' && line[1] == '\t';

    if (!bridge_authenticated) {
        if (is_hello && !strcmp(line + 2, auth_token)) {
            bridge_authenticated = 1;
            bridge_start_attempts = 0;
            log_printf("bridge authenticated");
            return 1;
        }
        log_printf("bad token, dropping");
        bridge_drop();
        return 0;
    }

    if (is_command) run_bridge_command(line + 2);
    return 1;
}

static void handle_bridge_lines(void)
{
    char *newline;
    while ((newline = strchr(receive_buffer, '\n'))) {
        *newline = 0;
        if (!handle_bridge_line(receive_buffer)) return;

        int consumed = (int)(newline - receive_buffer) + 1;
        memmove(receive_buffer, receive_buffer + consumed, receive_length - consumed + 1);
        receive_length -= consumed;
    }

    if (receive_length >= (int)sizeof receive_buffer - 1) bridge_drop(); /* a line that never ends */
}

static void poll_bridge(void)
{
    if (listen_socket == INVALID_SOCKET) return;

    if (bridge_socket == INVALID_SOCKET) {
        accept_bridge_connection();
        return;
    }
    if (!receive_from_bridge()) return;
    handle_bridge_lines();
}

/* ---- sending state to the bridge ---- */

static void send_metadata_to_bridge(void)
{
    wchar_t artist[256], title[512];
    split_artist_and_title(current.title, artist, 256, title, 512);

    char artist8[600], title8[1100], uri8[1200], artist_esc[1300], title_esc[2300], uri_esc[2500], line[8000];
    to_utf8(artist, artist8, sizeof artist8);
    to_utf8(current.title[0] ? title : L"", title8, sizeof title8);
    file_uri(current.file, uri8, sizeof uri8);
    escape_field(artist8, artist_esc, sizeof artist_esc);
    escape_field(title8, title_esc, sizeof title_esc);
    escape_field(uri8, uri_esc, sizeof uri_esc);

    int has_track = current.title[0] || current.file[0];
    /* fields: title, artist, album (WACUP's title string has none), uri, track id */
    snprintf(line, sizeof line, "M\t%s\t%s\t\t%s\t%d\n", title_esc, artist_esc, uri_esc, has_track ? track_serial : 0);
    bridge_send(line);
}

static void send_status_to_bridge(void)
{
    char line[256];
    snprintf(line, sizeof line, "S\t%s\t%lld\t%lld\t%d\t%d\t%d\t%d\t%d\n", play_state_name(current.play_state),
             current.position_us, current.length_us, current.volume_permille, current.shuffle, current.repeat,
             current.can_prev, current.can_next);
    bridge_send(line);
}

/* ================= poll loop ================= */

static UINT_PTR poll_timer;

static int status_fields_changed(const PlayerState *a, const PlayerState *b)
{
    return a->play_state != b->play_state || a->length_us != b->length_us || a->volume_permille != b->volume_permille ||
           a->shuffle != b->shuffle || a->repeat != b->repeat || a->can_prev != b->can_prev ||
           a->can_next != b->can_next;
}

/* The position moves on its own while playing, so only a jump or a long silence needs a resend. */
static int position_needs_resync(const PlayerState *next)
{
    DWORD since_last_send = GetTickCount() - last_sent_tick;
    long long extrapolated_us = last_sent.position_us;
    if (last_sent.play_state == PLAYBACK_PLAYING) extrapolated_us += (long long)since_last_send * 1000;

    return llabs(next->position_us - extrapolated_us) > 1500000 || since_last_send > 5000;
}

static void update_smtc(int track_changed, int play_state_changed)
{
    if (!smtc || !(track_changed || play_state_changed)) return;

    smtc_set_status(current.play_state);
    if (!track_changed) return;

    wchar_t artist[256], title[512];
    split_artist_and_title(current.title, artist, 256, title, 512);
    smtc_set_metadata(current.title[0] ? title : L"", artist, L"");
}

static VOID CALLBACK poll_wacup(HWND unused_hwnd, UINT unused_message, UINT_PTR unused_id, DWORD unused_time)
{
    if (!plugin.hwndParent || !IsWindow(plugin.hwndParent)) return;
    if (mpris_enabled && on_wine) poll_bridge();

    PlayerState next;
    read_player_state(&next);

    int track_changed = wcscmp(next.file, current.file) || wcscmp(next.title, current.title) ||
                        next.playlist_pos != current.playlist_pos;
    int play_state_changed = next.play_state != current.play_state;
    if (track_changed) {
        track_serial++;
        metadata_dirty = 1;
        state_dirty = 1;
    }
    if (status_fields_changed(&next, &current) || position_needs_resync(&next)) state_dirty = 1;
    current = next;

    update_smtc(track_changed, play_state_changed);

    if (state_dirty && bridge_socket != INVALID_SOCKET && bridge_authenticated) {
        if (metadata_dirty) send_metadata_to_bridge();
        send_status_to_bridge();
        last_sent = current;
        last_sent_tick = GetTickCount();
        state_dirty = metadata_dirty = 0;
    }
}

/* ================= Configure dialog ================= */

#define ID_MPRIS_CHECKBOX 101
#define ID_SMTC_CHECKBOX  102

static HWND config_window;
static HWND mpris_checkbox;
static HWND smtc_checkbox;
static int config_done;

static int is_checked(HWND checkbox)
{
    return SendMessageW(checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

static void set_checked(HWND checkbox, int checked)
{
    SendMessageW(checkbox, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
}

static void close_config_dialog(HWND dialog)
{
    config_done = 1;
    DestroyWindow(dialog);
}

static LRESULT CALLBACK config_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    int is_command = message == WM_COMMAND;

    if (is_command && LOWORD(wparam) == IDOK) {
        mpris_enabled = is_checked(mpris_checkbox);
        smtc_enabled = is_checked(smtc_checkbox);
        write_ini_flag(INI_SECTION, L"mpris", mpris_enabled, ini_path);
        write_ini_flag(INI_SECTION, L"smtc", smtc_enabled, ini_path);
        close_config_dialog(hwnd);
        return 0;
    }
    if ((is_command && LOWORD(wparam) == IDCANCEL) || message == WM_CLOSE) {
        close_config_dialog(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void config(void)
{
    if (config_window) {
        SetForegroundWindow(config_window);
        return;
    }

    HWND owner = config_owner_window(plugin.hwndParent);
    config_window = create_config_window(L"gen_mpris_cfg", L"gen_mpris", config_window_proc, 420, 230, owner);

    create_child_control(config_window, L"STATIC",
                         L"Shows WACUP in the desktop's media controls. Changes apply after restarting WACUP.", SS_LEFT,
                         12, 10, 390, 32, 0);

    const wchar_t *mpris_label = on_wine ? L"MPRIS (Linux media keys, applets, playerctl) - needs python3 + PyGObject"
                                         : L"MPRIS (only used under Wine)";
    mpris_checkbox = create_child_control(config_window, L"BUTTON", mpris_label, BS_AUTOCHECKBOX | WS_TABSTOP, 12, 52,
                                          390, 22, ID_MPRIS_CHECKBOX);
    smtc_checkbox = create_child_control(config_window, L"BUTTON", L"Windows System Media Transport Controls (SMTC)",
                                         BS_AUTOCHECKBOX | WS_TABSTOP, 12, 80, 390, 22, ID_SMTC_CHECKBOX);
    set_checked(mpris_checkbox, mpris_enabled);
    set_checked(smtc_checkbox, smtc_enabled);

    create_child_control(config_window, L"STATIC",
                         L"Other options (python path, log) are in gen_mpris.ini next to the plugin.", SS_LEFT, 12, 112,
                         390, 32, 0);
    create_child_control(config_window, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 230, 152, 80, 26, IDOK);
    create_child_control(config_window, L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 320, 152, 80, 26, IDCANCEL);

    config_done = 0;
    run_config_dialog(config_window, owner, &config_done);
    config_window = NULL;
}

/* ================= plugin entry points ================= */

static int init(void)
{
    load_settings();

    if (logging) {
        wchar_t path[MAX_PATH];
        swprintf(path, MAX_PATH, L"%ls\\gen_mpris.log", plugin_dir);
        log_file = _wfopen(path, L"w");
    }
    log_printf("gen_mpris init wine=%d mpris=%d smtc=%d hwnd=%p", on_wine, mpris_enabled, smtc_enabled,
               plugin.hwndParent);

    if (smtc_enabled) smtc_init();
    if (mpris_enabled && on_wine) mpris_init();
    poll_timer = SetTimer(NULL, 0, POLL_INTERVAL_MS, poll_wacup);
    return 0;
}

static void quit(void)
{
    if (poll_timer) KillTimer(NULL, poll_timer);
    poll_timer = 0;

    smtc_quit();
    bridge_drop();
    if (listen_socket != INVALID_SOCKET) closesocket(listen_socket);
    listen_socket = INVALID_SOCKET;

    if (log_file) fclose(log_file);
    log_file = NULL;
}

static winampGeneralPurposePlugin plugin = {
    GEN_PLUGIN_VERSION, "gen_mpris (MPRIS / SMTC media controls)", init, config, quit, NULL, NULL};

__declspec(dllexport) winampGeneralPurposePlugin *winampGetGeneralPurposePlugin(void)
{
    return &plugin;
}

__declspec(dllexport) int winampUninstallPlugin(HINSTANCE instance, HWND parent, int reason)
{
    return 0;
}
