/* AppSandbox browser transport.
 *
 * The native WebView2/WKWebView front-end talks to its host through
 * postMessage. This file provides the same `hostBridge.send(action, data)`
 * and `window.onHostMessage(message)` surface over the local HTTP API.
 *
 * Only active when the page is loaded by a real browser. Native WebView2 and
 * WKWebView keep their existing transport untouched. */
'use strict';

(function() {
    var isNative = !!(window.chrome && window.chrome.webview) ||
                   !!(window.webkit && window.webkit.messageHandlers &&
                      window.webkit.messageHandlers.host);
    if (isNative) return;
    if (!window.AsbApi) return;

    var pending = [];
    var currentVms = {};
    var eventSource = null;
    var refreshTimer = null;
    var refreshInFlight = null;
    var started = false;
    var sessionActive = false;

    function emit(message) {
        if (typeof window.onHostMessage === 'function') {
            window.onHostMessage(message);
            return;
        }
        pending.push(message);
        if (pending.length > 50) pending.shift();
    }

    function flushPending() {
        if (typeof window.onHostMessage !== 'function') return;
        var copy = pending;
        pending = [];
        copy.forEach(function(message) { window.onHostMessage(message); });
    }

    function loginElements() {
        return {
            panel: document.getElementById('browser-login'),
            password: document.getElementById('browser-password'),
            remember: document.getElementById('browser-remember'),
            button: document.getElementById('browser-login-button'),
            error: document.getElementById('browser-login-error'),
            status: document.getElementById('browser-login-status')
        };
    }

    function showLogin(message) {
        var el = loginElements();
        if (!el.panel) return;
        sessionActive = false;
        var logoutButton = document.getElementById('browser-logout');
        if (logoutButton) logoutButton.hidden = true;
        var passwordButton = document.getElementById('browser-set-password');
        if (passwordButton) passwordButton.hidden = true;
        el.panel.hidden = false;
        document.body.classList.add('browser-auth-pending');
        if (message) {
            el.error.textContent = message;
            el.error.hidden = false;
        } else {
            el.error.textContent = '';
            el.error.hidden = true;
        }
        if (el.status) el.status.textContent = '';
        setTimeout(function() {
            if (el.password) el.password.focus();
        }, 30);
    }

    function hideLogin() {
        var el = loginElements();
        if (el.panel) el.panel.hidden = true;
        document.body.classList.remove('browser-auth-pending');
        var logoutButton = document.getElementById('browser-logout');
        if (logoutButton) logoutButton.hidden = false;
        var passwordButton = document.getElementById('browser-set-password');
        if (passwordButton) passwordButton.hidden = false;
    }

    function stopEvents() {
        if (eventSource) {
            eventSource.close();
            eventSource = null;
        }
    }

    function scheduleRefresh(delay) {
        if (!sessionActive) return;
        clearTimeout(refreshTimer);
        refreshTimer = setTimeout(function() { refreshAll(); }, delay || 300);
    }

    function reportError(error) {
        var message = error && error.message ? error.message : String(error || 'Request failed.');
        if (error && error.status === 401) {
            stopEvents();
            showLogin('Your session expired. Sign in again.');
            return;
        }
        emit({ type: 'log', message: 'Error: ' + message });
        emit({ type: 'alert', message: message });
    }

    async function snapshotFor(vmId) {
        try {
            return await window.AsbApi.get('/v1/vm-ids/' + encodeURIComponent(vmId) + '/snapshots');
        } catch (error) {
            if (error && error.status === 401) throw error;
            return null;
        }
    }

    function normalizeVm(vm, snap) {
        var snapshots = [];
        var baseBranches = [];
        var current = { snapIndex: -1, branchIndex: -1 };
        if (snap) {
            current = snap.current || current;
            baseBranches = (snap.baseBranches || []).map(function(branch) {
                return { name: branch.name, date: '', sizeGb: 0 };
            });
            snapshots = (snap.snapshots || []).map(function(item) {
                return {
                    name: item.name,
                    date: '',
                    branches: (item.branches || []).map(function(branch) {
                        return { name: branch.name, date: '', sizeGb: 0 };
                    })
                };
            });
        }
        var normalized = Object.assign({}, vm);
        normalized.buildingVhdx = !!vm.building;
        normalized.vhdxProgress = typeof vm.progress === 'number' ? vm.progress : 0;
        normalized.starting = vm.state === 'booting';
        normalized.shuttingDown = vm.state === 'stopping';
        normalized.sshEnabled = vm.sshEnabled !== undefined ? !!vm.sshEnabled :
            (!!vm.sshPort || (typeof vm.sshState === 'number' && vm.sshState !== 0));
        normalized.sshDeployKey = !!vm.sshDeployKey;
        normalized.sshKeyDeployed = vm.sshState === 4;
        normalized.hasSnapshots = snapshots.length > 0 || baseBranches.length > 0;
        normalized.snapshots = snapshots;
        normalized.baseBranches = baseBranches;
        normalized.snapCurrent = current.snapIndex;
        normalized.snapCurrentBranch = current.branchIndex;
        normalized.diskResizeAgentError = vm.diskResizeSupported === false ?
            (vm.diskResizeAgentError || 'Disk growth is not supported by this VM.') : '';
        return normalized;
    }

    async function loadState() {
        var results = await Promise.all([
            window.AsbApi.get('/v1/host'),
            window.AsbApi.get('/v1/vms'),
            window.AsbApi.get('/v1/templates')
        ]);
        var host = results[0];
        var vmList = (results[1] && results[1].vms) || [];
        var templates = (results[2] && results[2].templates) || [];
        var normalized = await Promise.all(vmList.map(async function(vm) {
            var snap = null;
            if (vm.running || vm.building) {
                snap = null;
            } else {
                snap = await snapshotFor(vm.id);
            }
            return normalizeVm(vm, snap);
        }));
        currentVms = {};
        normalized.forEach(function(vm) { currentVms[vm.id] = vm; });
        return { host: host, vms: normalized, templates: templates };
    }

    async function refreshAll() {
        if (!sessionActive) return;
        if (refreshInFlight) return refreshInFlight;
        refreshInFlight = (async function() {
            try {
                var state = await loadState();
                emit({
                    type: 'fullState',
                    vms: state.vms,
                    hostInfo: state.host,
                    adapters: state.host.adapters || [],
                    defaultAdapter: state.host.defaultAdapter || 0,
                    externalSwitches: state.host.externalSwitches || [],
                    templates: state.templates
                });
            } catch (error) {
                reportError(error);
            } finally {
                refreshInFlight = null;
            }
        })();
        return refreshInFlight;
    }

    function startEvents() {
        stopEvents();
        if (typeof EventSource !== 'function') return;
        eventSource = new EventSource('/v1/events');
        eventSource.onmessage = function(event) {
            var payload;
            try { payload = JSON.parse(event.data); } catch (e) { return; }
            if (!payload || !payload.event) return;
            switch (payload.event) {
                case 'log':
                    emit({ type: 'log', message: payload.message || '' });
                    break;
                case 'alert':
                    emit({ type: 'alert', message: payload.message || 'Operation failed.' });
                    break;
                case 'vmListChanged':
                case 'vmStateChanged':
                case 'vmProgress':
                case 'templateStateChanged':
                case 'templateProgress':
                    scheduleRefresh(350);
                    break;
            }
        };
        eventSource.onerror = function() {
            /* EventSource reconnects automatically. Verify the session after a
               short delay; 401 means the service restarted or the session expired. */
            setTimeout(async function() {
                if (!sessionActive) return;
                try {
                    var current = await window.AsbApi.session();
                    if (!current) {
                        stopEvents();
                        showLogin('Your session expired. Sign in again.');
                    }
                } catch (e) { /* keep reconnecting */ }
            }, 1500);
        };
    }

    async function activateSession() {
        if (sessionActive) return;
        sessionActive = true;
        hideLogin();
        await refreshAll();
        if (sessionActive) startEvents();
    }

    async function begin() {
        if (started) return;
        started = true;
        flushPending();
        try {
            var current = await window.AsbApi.session();
            if (current && current.authenticated) {
                await activateSession();
                return;
            }
        } catch (e) { /* fall through to login */ }
        showLogin('');
    }

    async function signIn() {
        var el = loginElements();
        if (!el.password || !el.button) return;
        var value = el.password.value;
        if (!value) {
            showLogin('Enter the UI password or API token.');
            return;
        }
        el.button.disabled = true;
        el.status.textContent = 'Signing in...';
        el.error.hidden = true;
        try {
            await window.AsbApi.login(value, !!(el.remember && el.remember.checked));
            el.password.value = '';
            await activateSession();
        } catch (error) {
            showLogin(error.message || 'Sign-in failed.');
        } finally {
            el.button.disabled = false;
            if (el.status) el.status.textContent = '';
        }
    }

    async function logout() {
        stopEvents();
        sessionActive = false;
        await window.AsbApi.logout();
        currentVms = {};
        emit({ type: 'fullState', vms: [], hostInfo: null, adapters: null, templates: [] });
        showLogin('');
    }

    function showInfo(title, text) {
        var overlay = document.createElement('div');
        overlay.className = 'modal-overlay active browser-info-overlay';
        var modal = document.createElement('div');
        modal.className = 'modal wide';
        var heading = document.createElement('h3');
        heading.textContent = title;
        var pre = document.createElement('pre');
        pre.className = 'browser-info-text';
        pre.textContent = text;
        var buttons = document.createElement('div');
        buttons.className = 'modal-buttons';
        var close = document.createElement('button');
        close.className = 'primary';
        close.textContent = 'Close';
        close.onclick = function() { overlay.remove(); };
        buttons.appendChild(close);
        modal.appendChild(heading);
        modal.appendChild(pre);
        modal.appendChild(buttons);
        overlay.appendChild(modal);
        overlay.onclick = function(e) { if (e.target === overlay) overlay.remove(); };
        document.body.appendChild(overlay);
        close.focus();
    }

    async function sshInfo(vmId) {
        try {
            var info = await window.AsbApi.get('/v1/vm-ids/' + encodeURIComponent(vmId) + '/sshInfo');
            var command = 'ssh';
            if (info.keyDeployed) command += ' -i "C:\\ProgramData\\AppSandbox\\ssh\\id_appsandbox" -o IdentitiesOnly=yes';
            command += ' -p ' + info.port + ' -l ' + info.user + ' 127.0.0.1';
            showInfo('SSH — ' + (currentVms[vmId] ? currentVms[vmId].name : vmId),
                     command + '\n\nRun this on the AppSandbox host. The SSH proxy listens on host loopback only.');
        } catch (error) {
            reportError(error);
        }
    }

    function editBody(field, data) {
        var value = data.value;
        var body = {};
        switch (field) {
            case 'ramMb': body.ramMb = Number(value); break;
            case 'cpuCores': body.cpuCores = Number(value); break;
            case 'hddGb': body.hddGb = Number(value); break;
            case 'gpuMode':
                body.gpuMode = Number(value);
                if (data.gpuId !== undefined) body.gpuId = data.gpuId || '';
                break;
            case 'gpuPartitionCount': body.gpuPartitionCount = Number(value); break;
            case 'networkMode':
                body.networkMode = Number(value);
                if (Number(value) === 2 && data.netAdapter !== undefined)
                    body.netAdapter = data.netAdapter || '';
                break;
            case 'vlanId': body.vlanId = Number(value); break;
            case 'autoStart': body.autoStart = (value === true || value === 'true' || value === '1'); break;
            case 'autoStartOrder': body.autoStartOrder = Number(value); break;
            case 'autoStartDelayMs': body.autoStartDelayMs = Number(value); break;
            case 'name': body.name = String(value); break;
            default: return null;
        }
        return body;
    }

    async function sendAction(action, data) {
        data = data || {};
        var vmId = data.vmId;
        var vmPath = vmId ? '/v1/vm-ids/' + encodeURIComponent(vmId) : '';
        try {
            switch (action) {
                case 'uiReady':
                    await begin();
                    break;
                case 'getAdapters':
                case 'selectVm':
                case 'setMinSize':
                    break;
                case 'log':
                    emit({ type: 'log', message: data.message || '' });
                    break;
                case 'getDiskSpace':
                    if (window.AsbFsBrowser && window.AsbFsBrowser.stat) {
                        var stat = await window.AsbFsBrowser.stat(data.path);
                        emit({ type: 'diskSpace', path: data.path, freeGb: stat.freeGb,
                               requestId: data.requestId });
                    } else {
                        emit({ type: 'diskSpace', path: data.path, freeGb: -1,
                               requestId: data.requestId });
                    }
                    break;
                case 'createVm': {
                    var payload = Object.assign({}, data);
                    var template = !!payload.isTemplate;
                    delete payload.isTemplate;
                    delete payload.adminConfirm;
                    await window.AsbApi.post(template ? '/v1/templates' : '/v1/vms', payload);
                    scheduleRefresh(100);
                    break;
                }
                case 'editVm': {
                    var body = editBody(data.field, data);
                    if (!body) throw new Error('Unsupported edit field: ' + data.field);
                    try {
                        await window.AsbApi.put(vmPath, body);
                        if (data.requestId) emit({ type: 'vmEditResult', requestId: data.requestId });
                    } catch (error) {
                        if (data.requestId) {
                            emit({ type: 'vmEditResult', requestId: data.requestId,
                                   error: error.message || 'Edit failed.' });
                        } else {
                            throw error;
                        }
                    }
                    scheduleRefresh(150);
                    break;
                }
                case 'startVm': {
                    var start = {};
                    if (typeof data.snapIndex === 'number') start.snapIndex = data.snapIndex;
                    if (typeof data.branchIndex === 'number') start.branchIndex = data.branchIndex;
                    if (data.branchName) start.branchName = data.branchName;
                    await window.AsbApi.post(vmPath + '/start', start);
                    scheduleRefresh(250);
                    break;
                }
                case 'shutdownVm':
                    await window.AsbApi.post(vmPath + '/shutdown', {});
                    scheduleRefresh(250);
                    break;
                case 'stopVm':
                    await window.AsbApi.post(vmPath + '/stop', {});
                    scheduleRefresh(250);
                    break;
                case 'deleteVm':
                    await window.AsbApi.post(vmPath + '/delete', {});
                    scheduleRefresh(250);
                    break;
                case 'snapTake':
                    await window.AsbApi.post(vmPath + '/snapshots',
                        data.name ? { name: data.name } : {});
                    scheduleRefresh(250);
                    break;
                case 'snapDelete':
                    await window.AsbApi.del(vmPath + '/snapshots/' + Number(data.snapIndex));
                    scheduleRefresh(250);
                    break;
                case 'snapDeleteBranch':
                    await window.AsbApi.del(vmPath + '/snapshots/' + Number(data.snapIndex) +
                                            '/branches/' + Number(data.branchIndex));
                    scheduleRefresh(250);
                    break;
                case 'snapRename': {
                    var rename = { name: data.name };
                    if (typeof data.branchIndex === 'number') rename.branchIndex = data.branchIndex;
                    await window.AsbApi.put(vmPath + '/snapshots/' + Number(data.snapIndex), rename);
                    scheduleRefresh(250);
                    break;
                }
                case 'rescanTemplates':
                    await window.AsbApi.post('/v1/templates/rescan', {});
                    scheduleRefresh(100);
                    break;
                case 'deleteTemplate': {
                    var templateId = data.templateId || data.name;
                    if (!templateId) break;
                    var templatePath = String(templateId).indexOf('template-') === 0
                        ? '/v1/template-ids/' + encodeURIComponent(templateId)
                        : '/v1/templates/' + encodeURIComponent(templateId);
                    await window.AsbApi.del(templatePath);
                    scheduleRefresh(100);
                    break;
                }
                case 'browseImage':
                    if (window.AsbFsBrowser) {
                        window.AsbFsBrowser.open({ mode: 'file', title: 'Select installer ISO',
                            initial: (document.getElementById('image-path') || {}).value || '',
                            onSelect: function(path) { emit({ type: 'browseResult', path: path }); }
                        });
                    } else {
                        var iso = window.prompt('ISO path on the AppSandbox host:',
                            (document.getElementById('image-path') || {}).value || '');
                        if (iso) emit({ type: 'browseResult', path: iso });
                    }
                    break;
                case 'browseDiskDirectory':
                    if (window.AsbFsBrowser) {
                        window.AsbFsBrowser.open({ mode: 'dir', title: 'Choose HDD folder',
                            initial: data.path || '',
                            onSelect: function(path) { emit({ type: 'diskDirectoryBrowseResult', path: path }); }
                        });
                    } else {
                        var dir = window.prompt('Disk folder on the AppSandbox host:', data.path || '');
                        if (dir) emit({ type: 'diskDirectoryBrowseResult', path: dir });
                    }
                    break;
                case 'sshConnect':
                    await sshInfo(vmId);
                    break;
                case 'connectIddVm':
                    if (window.AsbViewer && currentVms[vmId]) window.AsbViewer.open(currentVms[vmId]);
                    else showInfo('Guest display', 'The interactive viewer is not available in this build. Use SSH or RDP for the guest desktop.');
                    break;
                case 'enableFeature':
                case 'enableFeatureReboot':
                    showInfo('Virtual Machine Platform',
                        'The service already runs with the required platform. If the feature is missing, enable it on the host and restart the service.');
                    break;
                default:
                    console.warn('[browser bridge] unsupported action', action, data);
                    break;
            }
        } catch (error) {
            reportError(error);
        }
    }

    window.addEventListener('asb-unauthorized', function() {
        stopEvents();
        showLogin('Your session expired. Sign in again.');
    });

    function changePassword() {
        var overlay = document.createElement('div');
        overlay.className = 'modal-overlay active browser-info-overlay';
        var modal = document.createElement('div');
        modal.className = 'modal browser-password-modal';
        var heading = document.createElement('h3');
        heading.textContent = 'Set UI password';
        var help = document.createElement('p');
        help.className = 'browser-login-help';
        help.textContent = 'The password is stored as a salted PBKDF2 hash. It is independent of the rotating API token.';
        var first = document.createElement('input');
        first.type = 'password';
        first.autocomplete = 'new-password';
        first.placeholder = 'New password (at least 8 characters)';
        var second = document.createElement('input');
        second.type = 'password';
        second.autocomplete = 'new-password';
        second.placeholder = 'Confirm password';
        var error = document.createElement('p');
        error.className = 'browser-login-error';
        var buttons = document.createElement('div');
        buttons.className = 'modal-buttons';
        var cancel = document.createElement('button');
        cancel.textContent = 'Cancel';
        var save = document.createElement('button');
        save.className = 'primary';
        save.textContent = 'Save password';
        buttons.appendChild(cancel);
        buttons.appendChild(save);
        modal.appendChild(heading);
        modal.appendChild(help);
        modal.appendChild(first);
        modal.appendChild(second);
        modal.appendChild(error);
        modal.appendChild(buttons);
        overlay.appendChild(modal);
        document.body.appendChild(overlay);
        cancel.onclick = function() { overlay.remove(); };
        overlay.onclick = function(event) { if (event.target === overlay) overlay.remove(); };
        async function submit() {
            error.textContent = '';
            if (first.value.length < 8) { error.textContent = 'Use at least 8 characters.'; return; }
            if (first.value !== second.value) { error.textContent = 'Passwords do not match.'; return; }
            save.disabled = true;
            try {
                await window.AsbApi.post('/v1/ui/password', { password: first.value });
                first.value = '';
                second.value = '';
                overlay.remove();
                showInfo('UI password', 'UI password updated. It will be required for the next sign-in.');
            } catch (e) {
                error.textContent = e.message || 'Could not save the password.';
            } finally {
                save.disabled = false;
            }
        }
        save.onclick = submit;
        first.focus();
    }

    /* Host-side file/folder picker. The browser cannot read arbitrary host
       paths, so this uses the authenticated /v1/fs endpoint. */
    window.AsbFsBrowser = (function() {
        async function request(path, mode, filter) {
            return window.AsbApi.post('/v1/fs', {
                path: path,
                mode: mode === 'dir' ? 'dir' : 'file',
                filter: mode === 'dir' ? '' : (filter || '.iso')
            });
        }

        async function stat(path) {
            return window.AsbApi.post('/v1/fs/stat', { path: path });
        }

        function open(options) {
            options = options || {};
            var mode = options.mode === 'dir' ? 'dir' : 'file';
            var current = options.initial || 'C:\\';
            var parent = '';
            var selected = '';
            var overlay = document.createElement('div');
            overlay.className = 'modal-overlay active browser-fs-overlay';
            var modal = document.createElement('div');
            modal.className = 'modal wide browser-fs-modal';
            var heading = document.createElement('h3');
            heading.textContent = options.title || (mode === 'dir' ? 'Choose a folder' : 'Choose a file');
            var row = document.createElement('div');
            row.className = 'browser-fs-path-row';
            var input = document.createElement('input');
            input.type = 'text';
            input.value = current;
            input.spellcheck = false;
            var refresh = document.createElement('button');
            refresh.textContent = 'Open';
            var up = document.createElement('button');
            up.textContent = 'Up';
            row.appendChild(input);
            row.appendChild(refresh);
            row.appendChild(up);
            var info = document.createElement('p');
            info.className = 'browser-fs-info';
            var list = document.createElement('div');
            list.className = 'browser-fs-list';
            var buttons = document.createElement('div');
            buttons.className = 'modal-buttons';
            var cancel = document.createElement('button');
            cancel.textContent = 'Cancel';
            var select = document.createElement('button');
            select.className = 'primary';
            select.textContent = mode === 'dir' ? 'Choose Folder' : 'Choose File';
            buttons.appendChild(cancel);
            buttons.appendChild(select);
            modal.appendChild(heading);
            modal.appendChild(row);
            modal.appendChild(info);
            modal.appendChild(list);
            modal.appendChild(buttons);
            overlay.appendChild(modal);
            document.body.appendChild(overlay);

            function close() { overlay.remove(); }

            function render(result) {
                current = result.path;
                parent = result.parent || '';
                input.value = current;
                info.textContent = (result.freeGb >= 0 ? result.freeGb + ' GB free' : '') +
                    (result.isDirectory === false ? ' · file' : '');
                list.textContent = '';
                var entries = result.entries || [];
                if (!entries.length) {
                    var empty = document.createElement('div');
                    empty.className = 'browser-fs-empty';
                    empty.textContent = 'No matching entries.';
                    list.appendChild(empty);
                }
                entries.forEach(function(entry) {
                    var button = document.createElement('button');
                    button.className = 'browser-fs-entry' + (entry.isDir ? ' is-dir' : '');
                    button.textContent = (entry.isDir ? '[DIR]  ' : '       ') + entry.name;
                    button.title = entry.path;
                    button.onclick = function() {
                        if (entry.isDir) {
                            load(entry.path);
                        } else {
                            selected = entry.path;
                            input.value = entry.path;
                            Array.prototype.forEach.call(list.children, function(child) {
                                child.classList.remove('selected');
                            });
                            button.classList.add('selected');
                        }
                    };
                    button.ondblclick = function() {
                        if (!entry.isDir) {
                            selected = entry.path;
                            accept();
                        }
                    };
                    list.appendChild(button);
                });
            }

            async function load(path) {
                try {
                    var result = await request(path, mode, options.filter);
                    render(result);
                } catch (error) {
                    info.textContent = error.message || 'Cannot read this folder.';
                }
            }

            function accept() {
                var value = input.value.trim() || current;
                if (mode === 'file') {
                    if (!selected || selected !== value) {
                        info.textContent = 'Select an ISO file from the list.';
                        return;
                    }
                    value = selected;
                }
                if (options.onSelect) options.onSelect(value);
                close();
            }

            refresh.onclick = function() { load(input.value.trim()); };
            input.onkeydown = function(event) { if (event.key === 'Enter') load(input.value.trim()); };
            up.onclick = function() { if (parent) load(parent); };
            cancel.onclick = close;
            select.onclick = accept;
            overlay.onclick = function(event) { if (event.target === overlay) close(); };
            load(current);
        }

        return { open: open, stat: stat };
    })();

    window.AsbBrowserBridge = {
        create: function() {
            return {
                send: function(action, data) { sendAction(action, data); },
                isWebView2: false,
                isWKWebView: false,
                isMac: false,
                isBrowser: true,
                showLogin: showLogin,
                logout: logout
            };
        }
    };

    /* The login form is in index.html. Wire it before app.js calls uiReady. */
    document.addEventListener('DOMContentLoaded', function() {
        var el = loginElements();
        if (!el.button) return;
        var form = document.getElementById('browser-login-form');
        if (form) form.addEventListener('submit', function(event) {
            event.preventDefault();
            signIn();
        });
        else el.button.addEventListener('click', signIn);
        if (el.password) el.password.addEventListener('keydown', function(event) {
            if (event.key === 'Enter') { event.preventDefault(); signIn(); }
        });
        var logoutButton = document.getElementById('browser-logout');
        if (logoutButton) logoutButton.addEventListener('click', logout);
        var passwordButton = document.getElementById('browser-set-password');
        if (passwordButton) passwordButton.addEventListener('click', changePassword);
    });
})();
