#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ui_auth.h"
#include "asb_core.h"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

#define ASB_UI_HASH_PREFIX      L"pbkdf2-sha256"
#define ASB_UI_HASH_ITERATIONS  600000u
#define ASB_UI_SALT_BYTES       16u
#define ASB_UI_KEY_BYTES        32u
#define ASB_UI_SESSION_SLOTS    64
#define ASB_UI_SESSION_ID_HEX   64
#define ASB_UI_CSRF_HEX         32
#define ASB_UI_SESSION_12H      (12ull * 60ull * 60ull)
#define ASB_UI_SESSION_30D      (30ull * 24ull * 60ull * 60ull)
#define ASB_UI_LOGIN_SLOTS      32
#define ASB_UI_LOGIN_MAX        5
#define ASB_UI_LOGIN_BLOCK_SEC  60ull

typedef struct {
    char id[ASB_UI_SESSION_ID_HEX + 1];
    char csrf[ASB_UI_CSRF_HEX + 1];
    char ip[64];
    ULONGLONG created;
    ULONGLONG last;
    ULONGLONG expires;
    BOOL remember;
} UiSession;

typedef struct {
    char ip[64];
    unsigned failures;
    ULONGLONG blocked_until;
} UiLoginFail;

static INIT_ONCE g_ui_auth_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_ui_auth_cs;
static UiSession g_ui_sessions[ASB_UI_SESSION_SLOTS];
static UiLoginFail g_ui_login_fails[ASB_UI_LOGIN_SLOTS];

static BOOL CALLBACK ui_auth_init(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    (void)once; (void)parameter; (void)context;
    InitializeCriticalSection(&g_ui_auth_cs);
    return TRUE;
}

static void ui_auth_lock(void)
{
    InitOnceExecuteOnce(&g_ui_auth_once, ui_auth_init, NULL, NULL);
    EnterCriticalSection(&g_ui_auth_cs);
}

static void ui_auth_unlock(void)
{
    LeaveCriticalSection(&g_ui_auth_cs);
}

static BOOL random_hex(char *out, size_t hex_chars)
{
    unsigned char bytes[64];
    size_t bytes_needed = hex_chars / 2;
    static const char digits[] = "0123456789abcdef";
    if (!out || hex_chars == 0 || (hex_chars & 1) || bytes_needed > sizeof(bytes)) return FALSE;
    if (BCryptGenRandom(NULL, bytes, (ULONG)bytes_needed, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return FALSE;
    for (size_t i = 0; i < bytes_needed; ++i) {
        out[i * 2] = digits[bytes[i] >> 4];
        out[i * 2 + 1] = digits[bytes[i] & 15];
    }
    out[hex_chars] = 0;
    SecureZeroMemory(bytes, sizeof(bytes));
    return TRUE;
}

static BOOL constant_time_equal(const char *a, const char *b, size_t length)
{
    unsigned char diff = 0;
    if (!a || !b) return FALSE;
    for (size_t i = 0; i < length; ++i) diff |= (unsigned char)a[i] ^ (unsigned char)b[i];
    return diff == 0;
}

BOOL asb_ui_auth_token_equal(const char *a, const char *b)
{
    size_t length;
    if (!a || !b) return FALSE;
    length = strlen(a);
    if (length != strlen(b)) return FALSE;
    return constant_time_equal(a, b, length);
}

BOOL asb_ui_auth_configured(void)
{
    const wchar_t *hash = asb_get_ui_password_hash();
    return hash && hash[0] != 0;
}

static BOOL utf8_from_wide(const wchar_t *text, char *out, size_t capacity)
{
    int needed;
    if (!text || !out || capacity == 0) return FALSE;
    needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    if (needed <= 0 || (size_t)needed > capacity) return FALSE;
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, out, (int)capacity, NULL, NULL))
        return FALSE;
    return TRUE;
}

static BOOL base64_encode(const BYTE *bytes, DWORD length, wchar_t *out, size_t capacity)
{
    DWORD chars = 0;
    char *ascii = NULL;
    int wide_chars;
    BOOL ok = FALSE;
    if (!bytes || !out || capacity == 0) return FALSE;
    if (!CryptBinaryToStringA(bytes, length, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, NULL, &chars) || !chars)
        return FALSE;
    ascii = malloc((size_t)chars + 1);
    if (!ascii) return FALSE;
    if (!CryptBinaryToStringA(bytes, length, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, ascii, &chars))
        goto done;
    ascii[chars] = 0;
    wide_chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ascii, -1, out, (int)capacity);
    ok = wide_chars > 0;
done:
    free(ascii);
    return ok;
}

static BOOL base64_decode(const wchar_t *text, BYTE *out, DWORD *length)
{
    DWORD bytes = *length;
    char *ascii = NULL;
    int ascii_chars;
    BOOL ok = FALSE;
    if (!text || !out || !length) return FALSE;
    ascii_chars = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (ascii_chars <= 0) return FALSE;
    ascii = malloc((size_t)ascii_chars);
    if (!ascii) return FALSE;
    if (!WideCharToMultiByte(CP_UTF8, 0, text, -1, ascii, ascii_chars, NULL, NULL)) goto done;
    if (!CryptStringToBinaryA(ascii, 0, CRYPT_STRING_BASE64, out, &bytes, NULL, NULL)) goto done;
    *length = bytes;
    ok = TRUE;
done:
    free(ascii);
    return ok;
}

static BOOL derive_key(const wchar_t *password, const BYTE *salt, DWORD salt_bytes,
                       unsigned iterations, BYTE *key, DWORD key_bytes)
{
    BCRYPT_ALG_HANDLE alg = NULL;
    char utf8[1024];
    BOOL ok = FALSE;
    if (!utf8_from_wide(password, utf8, sizeof(utf8))) return FALSE;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) goto done;
    ok = BCryptDeriveKeyPBKDF2(alg, (PUCHAR)utf8, (ULONG)strlen(utf8),
                               (PUCHAR)salt, salt_bytes, iterations,
                               key, key_bytes, 0) == 0;
done:
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    SecureZeroMemory(utf8, sizeof(utf8));
    return ok;
}

BOOL asb_ui_auth_hash_password(const wchar_t *password, wchar_t *out, size_t out_capacity)
{
    BYTE salt[ASB_UI_SALT_BYTES], key[ASB_UI_KEY_BYTES];
    wchar_t salt64[128], key64[128];
    int written;
    BOOL ok = FALSE;
    if (!password || !password[0] || !out || out_capacity == 0) return FALSE;
    if (BCryptGenRandom(NULL, salt, sizeof(salt), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return FALSE;
    if (!derive_key(password, salt, sizeof(salt), ASB_UI_HASH_ITERATIONS, key, sizeof(key)))
        goto done;
    if (!base64_encode(salt, sizeof(salt), salt64, ARRAYSIZE(salt64))) goto done;
    if (!base64_encode(key, sizeof(key), key64, ARRAYSIZE(key64))) goto done;
    written = swprintf_s(out, out_capacity, L"%s$%u$%s$%s",
                         ASB_UI_HASH_PREFIX, ASB_UI_HASH_ITERATIONS, salt64, key64);
    ok = written > 0;
done:
    SecureZeroMemory(salt, sizeof(salt));
    SecureZeroMemory(key, sizeof(key));
    SecureZeroMemory(salt64, sizeof(salt64));
    SecureZeroMemory(key64, sizeof(key64));
    return ok;
}

static BOOL parse_hash(const wchar_t *hash, unsigned *iterations,
                       BYTE *salt, DWORD *salt_bytes,
                       BYTE *key, DWORD *key_bytes)
{
    wchar_t copy[256];
    wchar_t *context = NULL, *prefix, *iter, *salt_text, *key_text;
    wchar_t *extra;
    if (!hash || !iterations || !salt || !salt_bytes || !key || !key_bytes) return FALSE;
    if (wcslen(hash) >= ARRAYSIZE(copy)) return FALSE;
    wcscpy_s(copy, ARRAYSIZE(copy), hash);
    prefix = wcstok_s(copy, L"$", &context);
    iter = wcstok_s(NULL, L"$", &context);
    salt_text = wcstok_s(NULL, L"$", &context);
    key_text = wcstok_s(NULL, L"$", &context);
    extra = wcstok_s(NULL, L"$", &context);
    if (!prefix || !iter || !salt_text || !key_text || extra) goto fail;
    if (wcscmp(prefix, ASB_UI_HASH_PREFIX) != 0) goto fail;
    *iterations = (unsigned)_wtoi(iter);
    if (*iterations < 10000 || *iterations > 10000000) goto fail;
    *salt_bytes = (DWORD)sizeof(BYTE) * 128;
    if (!base64_decode(salt_text, salt, salt_bytes)) goto fail;
    *key_bytes = (DWORD)sizeof(BYTE) * 128;
    if (!base64_decode(key_text, key, key_bytes)) goto fail;
    if (*salt_bytes < 8 || *salt_bytes > 64 || *key_bytes < 16 || *key_bytes > 64) goto fail;
    return TRUE;
fail:
    SecureZeroMemory(copy, sizeof(copy));
    return FALSE;
}

BOOL asb_ui_auth_check_password(const wchar_t *password)
{
    const wchar_t *hash = asb_get_ui_password_hash();
    BYTE salt[128], expected[128], actual[128];
    DWORD salt_bytes = sizeof(salt), expected_bytes = sizeof(expected);
    unsigned iterations = 0;
    BOOL ok = FALSE;
    if (!password || !password[0] || !hash || !hash[0]) return FALSE;
    memset(salt, 0, sizeof(salt));
    memset(expected, 0, sizeof(expected));
    memset(actual, 0, sizeof(actual));
    if (!parse_hash(hash, &iterations, salt, &salt_bytes, expected, &expected_bytes)) goto done;
    if (!derive_key(password, salt, salt_bytes, iterations, actual, expected_bytes)) goto done;
    ok = constant_time_equal((const char *)actual, (const char *)expected, expected_bytes);
done:
    SecureZeroMemory(salt, sizeof(salt));
    SecureZeroMemory(expected, sizeof(expected));
    SecureZeroMemory(actual, sizeof(actual));
    return ok;
}

BOOL asb_ui_auth_login_allowed(const char *ip)
{
    ULONGLONG now = GetTickCount64() / 1000;
    BOOL allowed = TRUE;
    if (!ip) ip = "";
    ui_auth_lock();
    for (size_t i = 0; i < ARRAYSIZE(g_ui_login_fails); ++i) {
        UiLoginFail *entry = &g_ui_login_fails[i];
        if (!entry->ip[0] || strcmp(entry->ip, ip) != 0) continue;
        if (entry->blocked_until > now) allowed = FALSE;
        else if (entry->blocked_until) {
            entry->failures = 0;
            entry->blocked_until = 0;
        }
        break;
    }
    ui_auth_unlock();
    return allowed;
}

void asb_ui_auth_login_failed(const char *ip)
{
    ULONGLONG now = GetTickCount64() / 1000;
    UiLoginFail *free_slot = NULL, *match = NULL;
    if (!ip) ip = "";
    ui_auth_lock();
    for (size_t i = 0; i < ARRAYSIZE(g_ui_login_fails); ++i) {
        UiLoginFail *entry = &g_ui_login_fails[i];
        if (entry->ip[0] && strcmp(entry->ip, ip) == 0) { match = entry; break; }
        if (!free_slot && !entry->ip[0]) free_slot = entry;
    }
    if (!match) match = free_slot;
    if (match) {
        if (strcmp(match->ip, ip) != 0) {
            strncpy_s(match->ip, sizeof(match->ip), ip, _TRUNCATE);
            match->failures = 0;
            match->blocked_until = 0;
        }
        if (match->failures < 1000) ++match->failures;
        if (match->failures >= ASB_UI_LOGIN_MAX) match->blocked_until = now + ASB_UI_LOGIN_BLOCK_SEC;
    }
    ui_auth_unlock();
}

void asb_ui_auth_login_succeeded(const char *ip)
{
    if (!ip) ip = "";
    ui_auth_lock();
    for (size_t i = 0; i < ARRAYSIZE(g_ui_login_fails); ++i) {
        UiLoginFail *entry = &g_ui_login_fails[i];
        if (entry->ip[0] && strcmp(entry->ip, ip) == 0) {
            SecureZeroMemory(entry, sizeof(*entry));
            break;
        }
    }
    ui_auth_unlock();
}

static void session_clear(UiSession *session)
{
    if (session) SecureZeroMemory(session, sizeof(*session));
}

static BOOL session_is_live(const UiSession *session, ULONGLONG now)
{
    return session->id[0] && session->expires > now && session->last + ASB_UI_SESSION_12H > now;
}

BOOL asb_ui_auth_session_open(const char *ip, BOOL remember,
                              char *session_id, size_t session_capacity,
                              char *csrf, size_t csrf_capacity,
                              DWORD *max_age_seconds)
{
    UiSession *slot = NULL;
    ULONGLONG now = GetTickCount64() / 1000;
    if (!ip) ip = "";
    if (!session_id || session_capacity < ASB_UI_SESSION_ID_HEX + 1 ||
        !csrf || csrf_capacity < ASB_UI_CSRF_HEX + 1 || !max_age_seconds) return FALSE;
    ui_auth_lock();
    for (size_t i = 0; i < ARRAYSIZE(g_ui_sessions); ++i) {
        UiSession *entry = &g_ui_sessions[i];
        if (!session_is_live(entry, now)) {
            session_clear(entry);
            if (!slot) slot = entry;
        }
    }
    if (!slot) {
        /* Evict the oldest session if all slots are live. */
        slot = &g_ui_sessions[0];
        for (size_t i = 1; i < ARRAYSIZE(g_ui_sessions); ++i)
            if (g_ui_sessions[i].last < slot->last) slot = &g_ui_sessions[i];
        session_clear(slot);
    }
    session_clear(slot);
    if (!random_hex(slot->id, ASB_UI_SESSION_ID_HEX) ||
        !random_hex(slot->csrf, ASB_UI_CSRF_HEX)) {
        session_clear(slot);
        ui_auth_unlock();
        return FALSE;
    }
    strncpy_s(slot->ip, sizeof(slot->ip), ip, _TRUNCATE);
    slot->created = now;
    slot->last = now;
    slot->remember = remember;
    slot->expires = now + (remember ? ASB_UI_SESSION_30D : ASB_UI_SESSION_12H);
    strcpy_s(session_id, session_capacity, slot->id);
    strcpy_s(csrf, csrf_capacity, slot->csrf);
    *max_age_seconds = (DWORD)(remember ? ASB_UI_SESSION_30D : ASB_UI_SESSION_12H);
    ui_auth_unlock();
    return TRUE;
}

BOOL asb_ui_auth_session_validate(const char *session_id, const char *ip,
                                  const char *csrf_header, BOOL mutating,
                                  char *csrf_out, size_t csrf_out_capacity)
{
    UiSession *match = NULL;
    ULONGLONG now = GetTickCount64() / 1000;
    BOOL ok = FALSE;
    if (!session_id || strlen(session_id) != ASB_UI_SESSION_ID_HEX) return FALSE;
    if (!ip) ip = "";
    ui_auth_lock();
    for (size_t i = 0; i < ARRAYSIZE(g_ui_sessions); ++i) {
        UiSession *entry = &g_ui_sessions[i];
        if (entry->id[0] && constant_time_equal(entry->id, session_id, ASB_UI_SESSION_ID_HEX)) {
            match = entry;
            break;
        }
    }
    if (match && session_is_live(match, now) && strcmp(match->ip, ip) == 0) {
        if (!mutating || (csrf_header && csrf_header[0] &&
                          constant_time_equal(match->csrf, csrf_header, ASB_UI_CSRF_HEX))) {
            match->last = now;
            if (csrf_out && csrf_out_capacity > ASB_UI_CSRF_HEX)
                strcpy_s(csrf_out, csrf_out_capacity, match->csrf);
            ok = TRUE;
        }
    }
    ui_auth_unlock();
    return ok;
}

void asb_ui_auth_session_close(const char *session_id)
{
    if (!session_id) return;
    ui_auth_lock();
    for (size_t i = 0; i < ARRAYSIZE(g_ui_sessions); ++i) {
        if (g_ui_sessions[i].id[0] &&
            constant_time_equal(g_ui_sessions[i].id, session_id, ASB_UI_SESSION_ID_HEX))
            session_clear(&g_ui_sessions[i]);
    }
    ui_auth_unlock();
}
