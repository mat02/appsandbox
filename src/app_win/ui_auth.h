#ifndef UI_AUTH_H
#define UI_AUTH_H

#include <windows.h>

/* Browser UI authentication. The API bearer token stays the credential for
   scripts; these helpers add a stable UI password and short-lived sessions.

   Passwords are stored only as PBKDF2-HMAC-SHA256 hashes in vms.cfg. */

BOOL asb_ui_auth_configured(void);

/* Hash a plaintext password into the persisted config format. */
BOOL asb_ui_auth_hash_password(const wchar_t *password, wchar_t *out, size_t out_capacity);

/* Verify a plaintext password against the configured hash. */
BOOL asb_ui_auth_check_password(const wchar_t *password);

/* Constant-time comparison for the API bearer token. */
BOOL asb_ui_auth_token_equal(const char *a, const char *b);

/* Login throttling, keyed by the TCP peer address. */
BOOL asb_ui_auth_login_allowed(const char *ip);
void asb_ui_auth_login_failed(const char *ip);
void asb_ui_auth_login_succeeded(const char *ip);

/* Session lifecycle. Session IDs and CSRF tokens are lowercase hex. */
BOOL asb_ui_auth_session_open(const char *ip, BOOL remember,
                              char *session_id, size_t session_capacity,
                              char *csrf, size_t csrf_capacity,
                              DWORD *max_age_seconds);
BOOL asb_ui_auth_session_validate(const char *session_id, const char *ip,
                                  const char *csrf_header, BOOL mutating,
                                  char *csrf_out, size_t csrf_out_capacity);
void asb_ui_auth_session_close(const char *session_id);

#endif /* UI_AUTH_H */
