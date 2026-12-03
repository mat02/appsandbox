/* PC set-1 scan codes for the browser viewer. */
'use strict';

window.AsbKeyMap = (function() {
    var codes = {
        Escape: [1, false], Digit1: [2, false], Digit2: [3, false], Digit3: [4, false],
        Digit4: [5, false], Digit5: [6, false], Digit6: [7, false], Digit7: [8, false],
        Digit8: [9, false], Digit9: [10, false], Digit0: [11, false], Minus: [12, false],
        Equal: [13, false], Backspace: [14, false], Tab: [15, false],
        KeyQ: [16, false], KeyW: [17, false], KeyE: [18, false], KeyR: [19, false],
        KeyT: [20, false], KeyY: [21, false], KeyU: [22, false], KeyI: [23, false],
        KeyO: [24, false], KeyP: [25, false], BracketLeft: [26, false],
        BracketRight: [27, false], Enter: [28, false], ControlLeft: [29, false],
        KeyA: [30, false], KeyS: [31, false], KeyD: [32, false], KeyF: [33, false],
        KeyG: [34, false], KeyH: [35, false], KeyJ: [36, false], KeyK: [37, false],
        KeyL: [38, false], Semicolon: [39, false], Quote: [40, false],
        Backquote: [41, false], ShiftLeft: [42, false], Backslash: [43, false],
        KeyZ: [44, false], KeyX: [45, false], KeyC: [46, false], KeyV: [47, false],
        KeyB: [48, false], KeyN: [49, false], KeyM: [50, false], Comma: [51, false],
        Period: [52, false], Slash: [53, false], ShiftRight: [54, false],
        NumpadMultiply: [55, false], AltLeft: [56, false], Space: [57, false],
        CapsLock: [58, false], F1: [59, false], F2: [60, false], F3: [61, false],
        F4: [62, false], F5: [63, false], F6: [64, false], F7: [65, false],
        F8: [66, false], F9: [67, false], F10: [68, false], NumLock: [69, false],
        ScrollLock: [70, false], Numpad7: [71, false], Numpad8: [72, false],
        Numpad9: [73, false], NumpadSubtract: [74, false], Numpad4: [75, false],
        Numpad5: [76, false], Numpad6: [77, false], NumpadAdd: [78, false],
        Numpad1: [79, false], Numpad2: [80, false], Numpad3: [81, false],
        Numpad0: [82, false], NumpadDecimal: [83, false], F11: [87, false],
        F12: [88, false],
        IntlBackslash: [86, false], NumpadEnter: [28, true],
        ControlRight: [29, true], AltRight: [56, true], Home: [71, true],
        ArrowUp: [72, true], PageUp: [73, true], ArrowLeft: [75, true],
        ArrowRight: [77, true], End: [79, true], ArrowDown: [80, true],
        PageDown: [81, true], Insert: [82, true], Delete: [83, true],
        MetaLeft: [91, true], MetaRight: [92, true], ContextMenu: [93, true]
    };

    return {
        scan: function(code) { return codes[code] || null; }
    };
})();
