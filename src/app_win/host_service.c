/*
 * host_service.c -- native Windows service wrapper for the headless VM host.
 *
 * The service owns the process lifetime; vm_lifecycle.c owns VM start/stop
 * policy. Only one AppSandbox process can run at a time (Global mutex in
 * headless.c), so the GUI cannot run while this service is active.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <ole2.h>
#include <stdio.h>
#include <stdarg.h>
#include "host_service.h"
#include "headless.h"

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

#define ASB_SERVICE_NAME    L"AppSandboxHost"
#define ASB_SERVICE_DISPLAY L"App Sandbox Host"
#define ASB_SERVICE_DESC    L"App Sandbox VM host and lifecycle manager"

static SERVICE_STATUS_HANDLE g_status_handle;
static SERVICE_STATUS        g_status;
static HANDLE                g_service_stop;
static HANDLE                g_service_ready;
static HANDLE                g_service_worker;
static DWORD                 g_worker_exit = 1;
static volatile LONG         g_stop_requested;

static void cli_line(const wchar_t *fmt, ...)
{
    wchar_t text[4096];
    char utf8[8192];
    int bytes;
    HANDLE out;
    DWORD written;
    va_list ap;

    va_start(ap, fmt);
    _vsnwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, fmt, ap);
    va_end(ap);

    if (!GetConsoleWindow()) AttachConsole(ATTACH_PARENT_PROCESS);
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE)
        out = GetStdHandle(STD_ERROR_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return;
    bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8), NULL, NULL);
    if (bytes > 1) WriteFile(out, utf8, (DWORD)(bytes - 1), &written, NULL);
    WriteFile(out, "\r\n", 2, &written, NULL);
}

static void service_report(DWORD state, DWORD accepted, DWORD checkpoint, DWORD wait_hint)
{
    if (!g_status_handle) return;
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = state;
    g_status.dwControlsAccepted = accepted;
    g_status.dwWin32ExitCode = NO_ERROR;
    g_status.dwServiceSpecificExitCode = 0;
    g_status.dwCheckPoint = checkpoint;
    g_status.dwWaitHint = wait_hint;
    SetServiceStatus(g_status_handle, &g_status);
}

static void service_report_exit(DWORD state, DWORD exit_code, DWORD specific_exit)
{
    if (!g_status_handle) return;
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = state;
    g_status.dwControlsAccepted = 0;
    g_status.dwWin32ExitCode = exit_code;
    g_status.dwServiceSpecificExitCode = specific_exit;
    g_status.dwCheckPoint = 0;
    g_status.dwWaitHint = 0;
    SetServiceStatus(g_status_handle, &g_status);
}

static DWORD WINAPI service_control(DWORD control, DWORD event, void *data, void *context)
{
    (void)event; (void)data; (void)context;
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
    case SERVICE_CONTROL_PRESHUTDOWN:
        if (InterlockedExchange(&g_stop_requested, 1)) return NO_ERROR;
        service_report(SERVICE_STOP_PENDING, 0, 1, 200000);
        if (g_service_stop) SetEvent(g_service_stop);
        headless_request_stop();
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        if (g_status_handle) SetServiceStatus(g_status_handle, &g_status);
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static DWORD WINAPI service_worker(LPVOID unused)
{
    (void)unused;
    OleInitialize(NULL);
    g_worker_exit = (DWORD)run_headless(NULL, L"--headless");
    OleUninitialize();
    return g_worker_exit;
}

static void WINAPI service_main(DWORD argc, LPWSTR *argv)
{
    DWORD wait;
    HANDLE waits[2];
    (void)argc; (void)argv;

    g_status_handle = RegisterServiceCtrlHandlerExW(ASB_SERVICE_NAME, service_control, NULL);
    if (!g_status_handle) return;

    service_report(SERVICE_START_PENDING, 0, 1, 300000);

    g_service_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_service_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_service_stop || !g_service_ready) {
        service_report_exit(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 1);
        return;
    }

    /* These events are owned by the service and are not closed by
       run_headless(). */
    headless_set_stop_event(g_service_stop);
    headless_set_ready_event(g_service_ready);

    g_service_worker = CreateThread(NULL, 0, service_worker, NULL, 0, NULL);
    if (!g_service_worker) {
        service_report_exit(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 1);
        return;
    }

    waits[0] = g_service_ready;
    waits[1] = g_service_worker;
    wait = WaitForMultipleObjects(2, waits, FALSE, 300000);
    if (wait == WAIT_OBJECT_0 && !InterlockedCompareExchange(&g_stop_requested, 0, 0)) {
        service_report(SERVICE_RUNNING,
                       SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN |
                       SERVICE_ACCEPT_PRESHUTDOWN,
                       0, 0);
    } else {
        /* Startup failed, or a stop/shutdown arrived before readiness. */
        if (g_service_stop) SetEvent(g_service_stop);
        headless_request_stop();
    }

    WaitForSingleObject(g_service_worker, INFINITE);
    GetExitCodeThread(g_service_worker, &g_worker_exit);

    service_report_exit(SERVICE_STOPPED,
                        g_worker_exit ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR,
                        g_worker_exit);

    CloseHandle(g_service_worker);
    g_service_worker = NULL;
    headless_set_stop_event(NULL);
    headless_set_ready_event(NULL);
    if (g_service_stop) CloseHandle(g_service_stop);
    if (g_service_ready) CloseHandle(g_service_ready);
    g_service_stop = NULL;
    g_service_ready = NULL;
}

static BOOL is_admin(void)
{
    HANDLE token = NULL;
    TOKEN_ELEVATION elevation;
    DWORD size = 0;
    BOOL elevated = FALSE;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (GetTokenInformation(token, TokenElevation, &elevation,
                               sizeof(elevation), &size))
            elevated = elevation.TokenIsElevated;
        CloseHandle(token);
    }
    return elevated;
}

static BOOL under_appsandbox_program_files(const wchar_t *path)
{
    PWSTR base = NULL;
    BOOL ok = FALSE;
    size_t n;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_ProgramFiles, 0, NULL, &base)) || !base)
        return FALSE;
    n = wcslen(base);
    if (_wcsnicmp(path, base, n) == 0 && path[n] == L'\\') {
        const wchar_t *segment = path + n + 1;
        static const wchar_t app_dir[] = L"AppSandbox";
        size_t m = wcslen(app_dir);
        if (_wcsnicmp(segment, app_dir, m) == 0 &&
            (segment[m] == L'\\' || segment[m] == L'\0'))
            ok = TRUE;
    }
    CoTaskMemFree(base);
    return ok;
}

static BOOL set_service_config(SC_HANDLE service, const wchar_t *binary_path)
{
    SERVICE_DESCRIPTIONW description = { (LPWSTR)ASB_SERVICE_DESC };
    SERVICE_FAILURE_ACTIONSW failure = {0};
    SC_ACTION actions[3];
    SERVICE_PRESHUTDOWN_INFO preshutdown = {200000};
    SERVICE_DELAYED_AUTO_START_INFO delayed = {TRUE};
    int i;

    for (i = 0; i < 3; i++) {
        actions[i].Type = SC_ACTION_RESTART;
        actions[i].Delay = 60000;
    }
    failure.dwResetPeriod = 86400;
    failure.cActions = 3;
    failure.lpsaActions = actions;

    ChangeServiceConfig2W(service, SERVICE_CONFIG_DESCRIPTION, &description);
    ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS, &failure);
    ChangeServiceConfig2W(service, SERVICE_CONFIG_PRESHUTDOWN_INFO, &preshutdown);
    ChangeServiceConfig2W(service, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed);
    (void)binary_path;
    return TRUE;
}

static int install_service(void)
{
    wchar_t exe[MAX_PATH * 4], command[MAX_PATH * 4 + 32];
    SC_HANDLE scm = NULL, service = NULL;
    DWORD error;

    if (!is_admin()) {
        cli_line(L"Service installation requires an elevated Administrator prompt.");
        return 5;
    }
    if (!GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe))) {
        cli_line(L"Cannot resolve AppSandbox.exe path (%lu).", GetLastError());
        return 1;
    }
    if (!under_appsandbox_program_files(exe)) {
        cli_line(L"Refusing to install a LocalSystem service from a user-writable path:");
        cli_line(L"  %s", exe);
        cli_line(L"Deploy App Sandbox under %%ProgramFiles%%\\AppSandbox first.");
        return 5;
    }
    swprintf_s(command, ARRAYSIZE(command), L"\"%s\" --service", exe);

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        cli_line(L"OpenSCManager failed (%lu).", GetLastError());
        return 1;
    }

    service = CreateServiceW(scm, ASB_SERVICE_NAME, ASB_SERVICE_DISPLAY,
        SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
        SERVICE_ERROR_NORMAL, command, NULL, NULL, NULL, L"LocalSystem", NULL);
    if (!service) {
        error = GetLastError();
        if (error != ERROR_SERVICE_EXISTS) {
            cli_line(L"CreateService failed (%lu).", error);
            CloseServiceHandle(scm);
            return 1;
        }
        service = OpenServiceW(scm, ASB_SERVICE_NAME, SERVICE_ALL_ACCESS);
        if (!service) {
            cli_line(L"OpenService failed (%lu).", GetLastError());
            CloseServiceHandle(scm);
            return 1;
        }
        if (!ChangeServiceConfigW(service, SERVICE_WIN32_OWN_PROCESS,
                SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, command,
                NULL, NULL, NULL, L"LocalSystem", NULL, ASB_SERVICE_DISPLAY)) {
            cli_line(L"ChangeServiceConfig failed (%lu).", GetLastError());
            CloseServiceHandle(service);
            CloseServiceHandle(scm);
            return 1;
        }
    }

    set_service_config(service, exe);
    cli_line(L"Installed %s -> %s", ASB_SERVICE_NAME, command);
    cli_line(L"Start it with: sc.exe start %s", ASB_SERVICE_NAME);
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    return 0;
}

static int uninstall_service(void)
{
    SC_HANDLE scm, service;
    SERVICE_STATUS status;
    DWORD start;

    if (!is_admin()) {
        cli_line(L"Service removal requires an elevated Administrator prompt.");
        return 5;
    }
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        cli_line(L"OpenSCManager failed (%lu).", GetLastError());
        return 1;
    }
    service = OpenServiceW(scm, ASB_SERVICE_NAME,
        SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!service) {
        cli_line(L"Service %s is not installed.", ASB_SERVICE_NAME);
        CloseServiceHandle(scm);
        return 0;
    }

    if (ControlService(service, SERVICE_CONTROL_STOP, &status)) {
        start = GetTickCount() + 180000;
        while (QueryServiceStatus(service, &status) &&
               status.dwCurrentState != SERVICE_STOPPED &&
               GetTickCount() < start)
            Sleep(500);
    }
    if (!QueryServiceStatus(service, &status) ||
        status.dwCurrentState != SERVICE_STOPPED) {
        cli_line(L"Service %s did not reach STOPPED; not deleting it.", ASB_SERVICE_NAME);
        CloseServiceHandle(service);
        CloseServiceHandle(scm);
        return 1;
    }
    if (!DeleteService(service)) {
        cli_line(L"DeleteService failed (%lu).", GetLastError());
        CloseServiceHandle(service);
        CloseServiceHandle(scm);
        return 1;
    }
    cli_line(L"Removed %s.", ASB_SERVICE_NAME);
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    return 0;
}

BOOL asb_host_service_dispatch(int *result)
{
    int argc = 0, i;
    wchar_t **argv;
    BOOL handled = FALSE;

    *result = 1;
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return FALSE;

    for (i = 1; i < argc; i++) {
        if (!_wcsicmp(argv[i], L"--service")) {
            SERVICE_TABLE_ENTRYW table[] = {
                { (LPWSTR)ASB_SERVICE_NAME, service_main },
                { NULL, NULL }
            };
            *result = StartServiceCtrlDispatcherW(table) ? 0 : 1;
            handled = TRUE;
            break;
        }
        if (!_wcsicmp(argv[i], L"--install-service")) {
            *result = install_service();
            handled = TRUE;
            break;
        }
        if (!_wcsicmp(argv[i], L"--uninstall-service")) {
            *result = uninstall_service();
            handled = TRUE;
            break;
        }
    }

    LocalFree(argv);
    return handled;
}
