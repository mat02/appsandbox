/* Screenshot-based browser viewer.
 *
 * This is intentionally a low-frame-rate preview: the service has no
 * interactive desktop in service mode, so it cannot show the native IDD
 * window. For full-speed desktop work use RDP. */
'use strict';

window.AsbViewer = (function() {
    var active = null;

    function closeActive() {
        if (active && active.close) active.close();
    }

    function create(vm) {
        var closed = false;
        var controlling = false;
        var busy = false;
        var timer = null;
        var width = 0;
        var height = 0;
        var lastMove = 0;
        var base = '/v1/vm-ids/' + encodeURIComponent(vm.id);
        var overlay = document.createElement('div');
        overlay.className = 'modal-overlay active browser-viewer-overlay';
        var modal = document.createElement('div');
        modal.className = 'modal browser-viewer-modal';
        var header = document.createElement('div');
        header.className = 'browser-viewer-header';
        var title = document.createElement('h3');
        title.textContent = 'Guest display — ' + vm.name;
        var status = document.createElement('span');
        status.className = 'browser-viewer-status';
        status.textContent = 'Connecting...';
        header.appendChild(title);
        header.appendChild(status);

        var screen = document.createElement('div');
        screen.className = 'browser-viewer-screen';
        screen.tabIndex = 0;
        var image = document.createElement('img');
        image.alt = 'Guest desktop';
        image.draggable = false;
        screen.appendChild(image);

        var toolbar = document.createElement('div');
        toolbar.className = 'browser-viewer-toolbar';
        var controlButton = document.createElement('button');
        controlButton.className = 'primary';
        controlButton.textContent = 'Take control';
        var sasButton = document.createElement('button');
        sasButton.textContent = 'Ctrl+Alt+Del';
        var filesButton = document.createElement('button');
        filesButton.textContent = 'File transfer';
        var closeButton = document.createElement('button');
        closeButton.textContent = 'Close';
        toolbar.appendChild(controlButton);
        toolbar.appendChild(sasButton);
        toolbar.appendChild(filesButton);
        toolbar.appendChild(closeButton);

        var hint = document.createElement('p');
        hint.className = 'browser-viewer-hint';
        hint.textContent = 'Preview only. For CAD or low-latency work, use RDP from the host.';

        modal.appendChild(header);
        modal.appendChild(screen);
        modal.appendChild(toolbar);
        modal.appendChild(hint);
        overlay.appendChild(modal);
        document.body.appendChild(overlay);

        function setStatus(text) { status.textContent = text; }
        function setButtonState() {
            controlButton.textContent = controlling ? 'Release control' : 'Take control';
            controlButton.className = controlling ? '' : 'primary';
            sasButton.disabled = !controlling;
        }

        async function releaseControl() {
            if (!controlling) return;
            controlling = false;
            setButtonState();
            try { await window.AsbApi.del(base + '/input/control'); }
            catch (e) { /* session may already be gone */ }
        }

        function releaseKeepalive() {
            if (!controlling) return;
            controlling = false;
            try {
                fetch(base + '/input/control', {
                    method: 'DELETE',
                    headers: { 'X-ASB-CSRF': window.AsbApi.csrf() },
                    credentials: 'same-origin',
                    keepalive: true
                });
            } catch (e) { /* best effort during unload */ }
        }

        async function takeControl() {
            if (controlling) { await releaseControl(); return; }
            try {
                await window.AsbApi.post(base + '/input/control', {
                    identity: 'AppSandbox Browser UI',
                    vendor: 'AppSandbox',
                    model: 'human',
                    purpose: 'Interactive browser viewer'
                });
                controlling = true;
                setButtonState();
                setStatus('Control active');
                screen.focus();
            } catch (error) {
                setStatus(error.message || 'Control is held by another session');
            }
        }

        async function capture() {
            if (closed) return;
            if (busy) { timer = setTimeout(capture, 800); return; }
            busy = true;
            try {
                var shot = await window.AsbApi.post(base + '/screenshot', { timeoutMs: 4000 });
                if (closed) return;
                if (shot && shot.image && shot.image.data) {
                    width = shot.metadata.width;
                    height = shot.metadata.height;
                    image.src = 'data:' + (shot.image.mimeType || 'image/png') + ';base64,' + shot.image.data;
                    setStatus(width + '×' + height + (controlling ? ' · control active' : ' · preview'));
                }
            } catch (error) {
                if (closed) return;
                setStatus(error.message || 'Capture failed');
            } finally {
                busy = false;
                if (!closed) timer = setTimeout(capture, 900);
            }
        }

        function screenPoint(event) {
            if (!width || !height) return null;
            var rect = image.getBoundingClientRect();
            if (!rect.width || !rect.height) return null;
            var x = Math.floor((event.clientX - rect.left) * width / rect.width);
            var y = Math.floor((event.clientY - rect.top) * height / rect.height);
            if (x < 0 || y < 0 || x >= width || y >= height) return null;
            return { x: x, y: y };
        }

        async function sendActions(actions) {
            if (!controlling || closed || !actions.length) return;
            try { await window.AsbApi.post(base + '/input', { actions: actions }); }
            catch (error) { setStatus(error.message || 'Input failed'); }
        }

        function close() {
            if (closed) return;
            closed = true;
            clearTimeout(timer);
            releaseControl();
            if (active && active.overlay === overlay) active = null;
            overlay.remove();
            if (document.activeElement && screen.contains(document.activeElement))
                document.activeElement.blur();
        }

        filesButton.onclick = function() {
            window.open('/ui/file-explorer.html#vmId=' + encodeURIComponent(vm.id), '_blank', 'noopener');
        };
        controlButton.onclick = takeControl;
        sasButton.onclick = async function() {
            try { await window.AsbApi.post(base + '/sas', {}); setStatus('Sent Ctrl+Alt+Del'); }
            catch (error) { setStatus(error.message || 'Ctrl+Alt+Del failed'); }
        };
        closeButton.onclick = close;
        overlay.onclick = function(event) { if (event.target === overlay) close(); };

        screen.addEventListener('mousemove', function(event) {
            if (!controlling) return;
            var now = Date.now();
            if (now - lastMove < 70) return;
            lastMove = now;
            var point = screenPoint(event);
            if (point) sendActions([{ type: 'move', x: point.x, y: point.y, width: width, height: height }]);
        });
        screen.addEventListener('click', function(event) {
            if (!controlling) { setStatus('Choose Take control first'); return; }
            var point = screenPoint(event);
            if (point) sendActions([{ type: 'click', x: point.x, y: point.y, width: width, height: height, button: 0 }]);
            screen.focus();
        });
        screen.addEventListener('contextmenu', function(event) {
            if (!controlling) return;
            event.preventDefault();
            var point = screenPoint(event);
            if (point) sendActions([{ type: 'click', x: point.x, y: point.y, width: width, height: height, button: 1 }]);
        });
        screen.addEventListener('wheel', function(event) {
            if (!controlling) return;
            event.preventDefault();
            var delta = Math.max(-12000, Math.min(12000, -event.deltaY));
            sendActions([{ type: 'scroll', delta: delta }]);
        }, { passive: false });
        screen.addEventListener('keydown', function(event) {
            if (!controlling) return;
            var map = window.AsbKeyMap && window.AsbKeyMap.scan(event.code);
            if (!map) return;
            event.preventDefault();
            if (event.repeat) return;
            sendActions([{ type: 'key', scan: map[0], down: true, extended: map[1] }]);
        });
        screen.addEventListener('keyup', function(event) {
            if (!controlling) return;
            var map = window.AsbKeyMap && window.AsbKeyMap.scan(event.code);
            if (!map) return;
            event.preventDefault();
            sendActions([{ type: 'key', scan: map[0], down: false, extended: map[1] }]);
        });

        setButtonState();
        active = { overlay: overlay, close: close, releaseKeepalive: releaseKeepalive };
        capture();
        screen.focus();
        return active;
    }

    window.addEventListener('beforeunload', function() {
        if (active && active.releaseKeepalive) active.releaseKeepalive();
    });

    return {
        open: function(vm) {
            if (!vm || !vm.running) {
                window.alert('The VM must be running before opening the viewer.');
                return;
            }
            closeActive();
            create(vm);
        }
    };
})();
