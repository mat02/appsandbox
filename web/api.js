/* AppSandbox browser API client.
 * Same-origin only: the browser UI is served by AppSandboxHost, so no CORS
 * and no Authorization header are needed. Login establishes an HttpOnly
 * session cookie; mutating requests carry the CSRF token in X-ASB-CSRF. */
'use strict';

window.AsbApi = (function() {
    var CSRF_KEY = 'asb.csrf';

    function csrf() {
        try { return sessionStorage.getItem(CSRF_KEY) || ''; } catch (e) { return ''; }
    }

    function setCsrf(value) {
        try {
            if (value) sessionStorage.setItem(CSRF_KEY, value);
            else sessionStorage.removeItem(CSRF_KEY);
        } catch (e) { /* storage disabled: the session endpoint can refill it */ }
    }

    function clearCsrf() { setCsrf(''); }

    async function parse(res) {
        var text = await res.text();
        var data = null;
        if (text) {
            try { data = JSON.parse(text); }
            catch (e) { data = { error: { code: 'invalid_response', message: text.slice(0, 300) } }; }
        }
        return { res: res, data: data };
    }

    async function request(method, path, body) {
        var headers = { 'Accept': 'application/json' };
        if (body !== undefined) headers['Content-Type'] = 'application/json';
        if (method !== 'GET' && method !== 'HEAD') headers['X-ASB-CSRF'] = csrf();
        var res = await fetch(path, {
            method: method,
            headers: headers,
            credentials: 'same-origin',
            body: body === undefined ? undefined : JSON.stringify(body)
        });
        var parsed = await parse(res);
        if (!res.ok) {
            var error = new Error((parsed.data && parsed.data.error && parsed.data.error.message) ||
                                  ('HTTP ' + res.status));
            error.status = res.status;
            error.body = parsed.data;
            if (res.status === 401) window.dispatchEvent(new Event('asb-unauthorized'));
            throw error;
        }
        return parsed.data;
    }

    async function login(password, remember) {
        var res = await fetch('/v1/ui/login', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json', 'Accept': 'application/json' },
            credentials: 'same-origin',
            body: JSON.stringify({ password: password, remember: !!remember })
        });
        var parsed = await parse(res);
        if (!res.ok) {
            var error = new Error((parsed.data && parsed.data.error && parsed.data.error.message) ||
                                  'Sign-in failed.');
            error.status = res.status;
            throw error;
        }
        setCsrf(parsed.data && parsed.data.csrf);
        return parsed.data;
    }

    async function session() {
        var res = await fetch('/v1/ui/session', {
            method: 'GET',
            headers: { 'Accept': 'application/json' },
            credentials: 'same-origin'
        });
        var parsed = await parse(res);
        if (!res.ok) return null;
        setCsrf(parsed.data && parsed.data.csrf);
        return parsed.data;
    }

    async function logout() {
        try {
            await request('POST', '/v1/ui/logout', {});
        } catch (e) { /* leaving the local cookie is acceptable on a failed logout */ }
        clearCsrf();
    }

    function get(path) { return request('GET', path); }
    function post(path, body) { return request('POST', path, body === undefined ? {} : body); }
    function put(path, body) { return request('PUT', path, body === undefined ? {} : body); }
    function del(path, body) { return request('DELETE', path, body === undefined ? {} : body); }

    return {
        request: request,
        get: get,
        post: post,
        put: put,
        del: del,
        login: login,
        session: session,
        logout: logout,
        csrf: csrf
    };
})();
