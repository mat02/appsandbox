/*
 * vm_lifecycle.c -- one-shot VM auto-start and graceful host shutdown.
 *
 * This is intentionally not a general-purpose reconciler:
 *   - AutoStart is evaluated once per host start.
 *   - A manually stopped VM stays stopped until the next host start.
 *   - Start order and delay are serialized through one worker.
 */

#include "vm_lifecycle.h"
#include "asb_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <wchar.h>

#define AUTO_START_RUNNING_TIMEOUT_MS 120000
#define AUTO_START_STOP_TIMEOUT_MS    30000

typedef struct {
    UINT64 id;
    wchar_t name[256];
    DWORD order;
    DWORD delay_ms;
} AutoStartEntry;

static HANDLE                 g_thread;
static HANDLE                 g_stop_event;
static AsbLifecycleLogFn      g_logger;
static volatile LONG          g_active;
static volatile LONG          g_cancel_requested;

static void lifecycle_log(const wchar_t *fmt, ...)
{
    wchar_t message[1024];
    va_list ap;
    if (!g_logger) return;
    va_start(ap, fmt);
    _vsnwprintf_s(message, ARRAYSIZE(message), _TRUNCATE, fmt, ap);
    va_end(ap);
    g_logger(message);
}

static BOOL stop_requested(void)
{
    if (InterlockedCompareExchange(&g_cancel_requested, 1, 1) != 0) return TRUE;
    return g_stop_event && WaitForSingleObject(g_stop_event, 0) == WAIT_OBJECT_0;
}

/* Wait for a delay while remaining responsive to service stop. */
static BOOL wait_or_stop(DWORD delay_ms)
{
    if (!delay_ms) return !stop_requested();
    if (!g_stop_event) { Sleep(delay_ms); return TRUE; }
    return WaitForSingleObject(g_stop_event, delay_ms) == WAIT_TIMEOUT;
}

/* asb_vm_wait_running() blocks in 200 ms sleeps but has no cancellation.
   This local variant lets a service stop abort a slow boot promptly. */
static BOOL wait_running_or_stop(UINT64 id, DWORD timeout_ms)
{
    ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        VmInstance *inst;
        if (stop_requested()) return FALSE;
        inst = asb_find_vm_by_id(id);
        if (!inst) return FALSE;
        if (inst->running) return TRUE;
        if (!inst->starting && !inst->building_vhdx) return FALSE;
        if (GetTickCount64() >= deadline) return FALSE;
        if (g_stop_event)
            WaitForSingleObject(g_stop_event, 200);
        else
            Sleep(200);
    }
}

static int __cdecl compare_entries(const void *a, const void *b)
{
    const AutoStartEntry *ea = (const AutoStartEntry *)a;
    const AutoStartEntry *eb = (const AutoStartEntry *)b;
    if (ea->order < eb->order) return -1;
    if (ea->order > eb->order) return 1;
    return _wcsicmp(ea->name, eb->name);
}

static DWORD WINAPI lifecycle_thread(LPVOID unused)
{
    AutoStartEntry *entries = NULL;
    int count = 0, capacity = 0, i;
    (void)unused;

    for (i = 0; i < asb_vm_count(); i++) {
        VmInstance *inst = asb_vm_instance(asb_vm_get(i));
        if (!inst || inst->is_template || !inst->auto_start ||
            !inst->install_complete || inst->running || inst->starting ||
            inst->building_vhdx)
            continue;
        if (count == capacity) {
            int next = capacity ? capacity * 2 : 8;
            AutoStartEntry *grown = (AutoStartEntry *)realloc(entries,
                                      (size_t)next * sizeof(*entries));
            if (!grown) {
                lifecycle_log(L"auto-start: out of memory; stopping");
                free(entries);
                return 1;
            }
            entries = grown;
            capacity = next;
        }
        entries[count].id = inst->unique_id;
        wcscpy_s(entries[count].name, ARRAYSIZE(entries[count].name), inst->name);
        entries[count].order = inst->auto_start_order ? inst->auto_start_order : 100;
        entries[count].delay_ms = inst->auto_start_delay_ms;
        count++;
    }

    if (!count) {
        lifecycle_log(L"auto-start: no eligible VMs");
        free(entries);
        return 0;
    }

    qsort(entries, (size_t)count, sizeof(*entries), compare_entries);
    lifecycle_log(L"auto-start: %d VM(s) queued", count);

    for (i = 0; i < count; i++) {
        VmInstance *inst;
        HRESULT hr;

        if (i > 0 && !wait_or_stop(entries[i].delay_ms)) break;
        if (stop_requested()) break;

        inst = asb_find_vm_by_id(entries[i].id);
        if (!inst) {
            lifecycle_log(L"auto-start: \"%s\" was deleted; skipping", entries[i].name);
            continue;
        }
        if (inst->running) {
            lifecycle_log(L"auto-start: \"%s\" is already running", inst->name);
            continue;
        }
        if (inst->starting || inst->building_vhdx) {
            lifecycle_log(L"auto-start: \"%s\" is busy; skipping", inst->name);
            continue;
        }
        if (!inst->install_complete) {
            lifecycle_log(L"auto-start: \"%s\" is not installed; skipping", inst->name);
            continue;
        }

        lifecycle_log(L"auto-start: starting \"%s\"", inst->name);
        hr = asb_vm_start((AsbVm)inst, -1, -1, NULL);
        if (FAILED(hr)) {
            lifecycle_log(L"auto-start: \"%s\" start failed (0x%08X); retrying once",
                          inst->name, (unsigned)hr);
            if (!wait_or_stop(10000)) break;
            inst = asb_find_vm_by_id(entries[i].id);
            if (inst && !inst->running && !inst->starting && !inst->building_vhdx)
                hr = asb_vm_start((AsbVm)inst, -1, -1, NULL);
        }
        if (FAILED(hr)) {
            lifecycle_log(L"auto-start: \"%s\" start failed (0x%08X)", inst ? inst->name : entries[i].name, (unsigned)hr);
            continue;
        }
        if (hr == S_FALSE) {
            lifecycle_log(L"auto-start: \"%s\" was already running", inst->name);
            continue;
        }
        if (!wait_running_or_stop(entries[i].id, AUTO_START_RUNNING_TIMEOUT_MS)) {
            if (stop_requested())
                lifecycle_log(L"auto-start: stop requested while starting \"%s\"", inst->name);
            else
                lifecycle_log(L"auto-start: \"%s\" did not reach running state", inst->name);
        } else {
            lifecycle_log(L"auto-start: \"%s\" is running", inst->name);
        }
    }

    free(entries);
    lifecycle_log(L"auto-start: pass complete");
    return 0;
}

void asb_lifecycle_set_logger(AsbLifecycleLogFn fn)
{
    g_logger = fn;
}

void asb_lifecycle_start(void)
{
    if (g_thread) return;
    if (!g_stop_event) {
        g_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!g_stop_event) {
            lifecycle_log(L"auto-start: cannot create stop event");
            return;
        }
    }
    ResetEvent(g_stop_event);
    InterlockedExchange(&g_cancel_requested, 0);
    InterlockedExchange(&g_active, 1);
    g_thread = CreateThread(NULL, 0, lifecycle_thread, NULL, 0, NULL);
    if (!g_thread) {
        InterlockedExchange(&g_active, 0);
        lifecycle_log(L"auto-start: cannot create worker thread");
    }
}

void asb_lifecycle_stop(void)
{
    if (g_stop_event) SetEvent(g_stop_event);
    InterlockedExchange(&g_cancel_requested, 1);
    if (g_thread) {
        DWORD wait = WaitForSingleObject(g_thread, AUTO_START_STOP_TIMEOUT_MS);
        if (wait == WAIT_TIMEOUT) {
            /* The worker is still inside a long core operation. Keep its
               handles and cancellation state alive; closing them here would
               let the worker race a reused handle and lose cancellation. */
            lifecycle_log(L"auto-start: worker did not stop within timeout");
            return;
        }
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    InterlockedExchange(&g_active, 0);
    if (g_stop_event) {
        CloseHandle(g_stop_event);
        g_stop_event = NULL;
    }
}

BOOL asb_lifecycle_active(void)
{
    return InterlockedCompareExchange(&g_active, 1, 1) != 0;
}

void asb_shutdown_all_gracefully(DWORD timeout_ms)
{
    UINT64 ids[ASB_MAX_VMS];
    BOOL force_stop[ASB_MAX_VMS];
    int count = 0, i;
    ULONGLONG deadline = GetTickCount64() + timeout_ms;

    ZeroMemory(force_stop, sizeof(force_stop));

    /* Snapshot IDs first: stopping can compact the live array. Include
       starting VMs: they become running while this function waits, and must
       then receive the same graceful shutdown as already-running guests. */
    for (i = 0; i < asb_vm_count() && count < ASB_MAX_VMS; i++) {
        VmInstance *inst = asb_vm_instance(asb_vm_get(i));
        if (!inst || (!inst->running && !inst->starting) || inst->building_vhdx)
            continue;
        ids[count++] = inst->unique_id;
    }

    /* Ask already-running guests first so shutdown starts in parallel. If the
       guest agent is not available, there is no graceful path: force-stop now
       rather than waiting the full timeout for a shutdown that was never sent. */
    for (i = 0; i < count; i++) {
        VmInstance *inst = asb_find_vm_by_id(ids[i]);
        HRESULT hr;
        if (!inst || !inst->running || inst->starting) continue;
        lifecycle_log(L"shutdown: requesting \"%s\"", inst->name);
        hr = asb_vm_shutdown((AsbVm)inst);
        if (FAILED(hr)) {
            lifecycle_log(L"shutdown: guest agent unavailable for \"%s\"; forcing", inst->name);
            force_stop[i] = TRUE;
        }
    }

    for (i = 0; i < count; i++) {
        VmInstance *inst;
        HRESULT hr;
        DWORD remaining;

        if (GetTickCount64() >= deadline) break;

        /* Latecomers: asb_vm_start() flags `starting` only after its
           synchronous preamble, so a VM can enter the start path after the
           initial snapshot. Include it in the graceful pass. */
        {
            int k;
            for (k = 0; k < asb_vm_count() && count < ASB_MAX_VMS; k++) {
                VmInstance *cand = asb_vm_instance(asb_vm_get(k));
                int j, seen = FALSE;
                if (!cand || (!cand->running && !cand->starting) || cand->building_vhdx)
                    continue;
                for (j = 0; j < count; j++)
                    if (ids[j] == cand->unique_id) { seen = TRUE; break; }
                if (!seen) ids[count++] = cand->unique_id;
            }
        }

        /* Let an in-flight start settle before deciding whether it needs a
           guest shutdown or simply failed. */
        inst = asb_find_vm_by_id(ids[i]);
        while (inst && inst->starting && GetTickCount64() < deadline) {
            Sleep(200);
            inst = asb_find_vm_by_id(ids[i]);
        }
        if (!inst || !inst->running) continue;

        if (force_stop[i]) {
            lifecycle_log(L"shutdown: force-stopping \"%s\"", inst->name);
            asb_vm_stop((AsbVm)inst);
            continue;
        }

        if (!inst->shutdown_requested) {
            lifecycle_log(L"shutdown: requesting \"%s\"", inst->name);
            hr = asb_vm_shutdown((AsbVm)inst);
            if (FAILED(hr)) {
                lifecycle_log(L"shutdown: guest agent unavailable for \"%s\"; forcing", inst->name);
                asb_vm_stop((AsbVm)inst);
                continue;
            }
        }

        {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) {
                lifecycle_log(L"shutdown: deadline expired; forcing \"%s\"", inst->name);
                asb_vm_stop((AsbVm)inst);
                continue;
            }
            remaining = (DWORD)(deadline - now);
        }
        if (remaining > 1000) remaining -= 1000; /* leave room to stop it */
        if (FAILED(asb_vm_wait_stopped((AsbVm)inst, remaining))) {
            inst = asb_find_vm_by_id(ids[i]);
            if (inst && inst->running) {
                lifecycle_log(L"shutdown: force-stopping \"%s\" after timeout", inst->name);
                asb_vm_stop((AsbVm)inst);
            }
        }
    }
}
