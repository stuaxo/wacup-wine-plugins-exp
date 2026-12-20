/* Helpers shared by the plugins in this repository (header-only, include from exactly one .c file per DLL). */
#ifndef WACUP_PLUGIN_H
#define WACUP_PLUGIN_H

#include <windows.h>
#include <wchar.h>

/* The classic Winamp general-purpose plugin descriptor. */
typedef struct {
    int version;
    char *description;
    int (*init)(void);
    void (*config)(void);
    void (*quit)(void);
    HWND hwndParent;
    HINSTANCE hDllInstance;
} winampGeneralPurposePlugin;

#define GEN_PLUGIN_VERSION 0x10

static inline BOOL running_under_wine(void)
{
    return GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != NULL;
}

/* Directory that contains the plugin DLL, found from the address of any function inside it. */
static inline void get_plugin_dir(const void *address_in_module, wchar_t *dir, size_t capacity)
{
    HMODULE module = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)address_in_module, &module);
    GetModuleFileNameW(module, dir, (DWORD)capacity);

    wchar_t *last_slash = wcsrchr(dir, L'\\');
    if (last_slash) *last_slash = 0;
}

/* ---- Configure dialog helpers ---- */

static inline HWND create_child_control(HWND parent, const wchar_t *window_class, const wchar_t *text, DWORD style,
                                        int x, int y, int width, int height, int id)
{
    HWND control = CreateWindowExW(0, window_class, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height, parent,
                                   (HMENU)(UINT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(control, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return control;
}

/* Creates a small centred, topmost, modal-looking popup. The caller shows it and runs the message loop. */
static inline HWND create_config_window(const wchar_t *window_class, const wchar_t *title, WNDPROC window_proc,
                                        int width, int height, HWND owner)
{
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = window_class;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    RegisterClassW(&wc); /* fails harmlessly if the class already exists */

    int x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    return CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, window_class, title, WS_POPUP | WS_CAPTION | WS_SYSMENU,
                           x, y, width, height, owner, NULL, GetModuleHandleW(NULL), NULL);
}

/* Runs `dialog` modally over `owner` until *done becomes non-zero. */
static inline void run_config_dialog(HWND dialog, HWND owner, const int *done)
{
    ShowWindow(dialog, SW_SHOW);
    if (owner) EnableWindow(owner, FALSE);

    MSG msg;
    while (!*done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
}

static inline HWND config_owner_window(HWND wacup_window)
{
    return (wacup_window && IsWindow(wacup_window)) ? wacup_window : NULL;
}

static inline void write_ini_flag(const wchar_t *section, const wchar_t *key, int value, const wchar_t *ini_path)
{
    WritePrivateProfileStringW(section, key, value ? L"1" : L"0", ini_path);
}

#endif
