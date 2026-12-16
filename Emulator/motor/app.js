// ESP-EMU Browser Application
// Orchestrates UI, Web Worker, and terminal

(function() {
    'use strict';

    // --- State ---
    let worker = null;
    let terminal = null;
    let fitAddon = null;
    let isRunning = false;
    let firmwareLoaded = false;
    let romData = null;
    let romFilename = null;
    // The SD card each load puts in, as picked: { name, bytes }, or null.
    let sdCard = null;
    // The firmware file loaded last, loaded again when the card changes.
    let lastFirmware = null;
    // The relay: on or off, and the refusals already shown.
    let relayOn = false;
    let relayShown = new Set();
    let uartBytes = 0;

    // What the worker told us about the loaded machine.
    let machine = { chip: 'esp32c3', isXtensa: false, numHarts: 1, cyclesPerUs: 160 };

    // Labels for the embedded default ROMs (mirrors roms/ at build time).
    const ROM_DEFAULTS = {
        esp32: 'esp32 rev3 (embedded)',
        esp32c3: 'esp32c3 rev3 (embedded)',
        esp32c5: 'esp32c5 rev1.0 (embedded)',
        esp32c6: 'esp32c6 rev0 (embedded)',
        esp32h2: 'esp32h2 rev0 (embedded)',
        esp32p4: 'esp32p4 rev3 (embedded)',
        esp32s3: 'esp32s3 rev0 (embedded)',
        esp32s31: 'esp32s31 (embedded)',
    };

    // SOC_GPIO_PIN_COUNT per chip; S3 has register slots but no pads at 22-25,
    // ESP32 none at 24 and 28-31.
    const GPIO_COUNT = {
        esp32: 40, esp32c3: 22, esp32c5: 29, esp32c6: 31, esp32h2: 28,
        esp32p4: 55, esp32s3: 49, esp32s31: 32,
    };
    const GPIO_ABSENT = { esp32: new Set([24, 28, 29, 30, 31]), esp32s3: new Set([22, 23, 24, 25]) };

    // --- Register names ---
    const RV_REG_NAMES = [
        'zero', 'ra', 'sp', 'gp', 'tp', 't0', 't1', 't2',
        's0', 's1', 'a0', 'a1', 'a2', 'a3', 'a4', 'a5',
        'a6', 'a7', 's2', 's3', 's4', 's5', 's6', 's7',
        's8', 's9', 's10', 's11', 't3', 't4', 't5', 't6',
    ];
    // Matches the order WasmEmulator::registers() returns for Xtensa.
    const XT_WINDOW_NAMES = [
        'a0', 'a1', 'a2', 'a3', 'a4', 'a5', 'a6', 'a7',
        'a8', 'a9', 'a10', 'a11', 'a12', 'a13', 'a14', 'a15',
    ];
    const XT_WINDOW_ROLES = { a0: 'ret', a1: 'sp' };
    const XT_SPECIAL_NAMES = [
        'ps', 'sar', 'windowbase', 'windowstart',
        'exccause', 'excvaddr', 'epc1', 'lbeg', 'lend', 'lcount',
    ];

    const $ = (id) => document.getElementById(id);
    const hex8 = (v) => (v >>> 0).toString(16).padStart(8, '0');

    const RELAY_URL_KEY = 'espEmuRelayUrl';
    const RELAY_URL = 'ws://127.0.0.1:8787';
    const RELAY_TOKEN_KEY = 'espEmuRelayToken';
    // How often and how long the page asks a relay that does not answer yet
    const RELAY_POLL_MS = 1500;
    const RELAY_WAIT_MS = 10 * 60 * 1000;
    let relayToken = '';
    // Set while the page waits for the relay: its cancel function
    let relayWait = null;

    // 128 random bits in base64url, which esp-emu-relay --token takes as it is
    function newRelayToken() {
        const bytes = crypto.getRandomValues(new Uint8Array(16));
        return btoa(String.fromCharCode(...bytes)).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
    }

    function setRelayToken(token) {
        relayToken = token;
        try {
            localStorage.setItem(RELAY_TOKEN_KEY, token);
        } catch {
            // Storage blocked: the token lasts for this page only
        }
        $('relay-run-cmd').textContent = relayCommand();
    }

    function relayCommand(extra = '') {
        return `esp-emu-relay --token ${relayToken}${extra}`;
    }

    // `url` without its token, to keep or to show
    function withoutToken(url) {
        try {
            const u = new URL(url);
            u.searchParams.delete('token');
            return u.toString().replace(/\/$/, '');
        } catch {
            return url;
        }
    }

    const isLoopback = (u) => ['localhost', '127.0.0.1', '[::1]'].includes(u.hostname);

    // The URL to connect with: this page's token goes to a relay on this computer, unless the URL has one
    function relayConnectUrl(url) {
        try {
            const u = new URL(url);
            if (u.searchParams.has('token') || !isLoopback(u)) return url;
            u.searchParams.set('token', relayToken);
            return u.toString();
        } catch {
            return url;
        }
    }

    function netNote(text, warn) {
        $('net-note').className = warn ? 'note warn' : 'note';
        $('net-note').innerHTML = text;
    }

    // An HTTPS page can open wss:// anywhere, and ws:// only to this computer
    function reachableFromPage(url) {
        if (location.protocol !== 'https:') return true;
        try {
            const u = new URL(url);
            return u.protocol === 'wss:' || isLoopback(u);
        } catch {
            return false;
        }
    }

    function setNetButton(connected, label) {
        $('net-btn').textContent = label || (connected ? 'Disconnect' : 'Connect');
        $('net-btn').classList.toggle('primary', connected);
    }

    function showRelayHelp() {
        netNote('Start the relay with the command above, then click Connect. '
            + 'The firmware\'s TCP, UDP, DNS and NTP then reach the internet through it.');
    }

    async function wireRelayDownloads() {
        const { TARGETS, pickTarget, downloadUrl, installCommand } = window.RelayDownload;
        let hints = {};
        try {
            if (navigator.userAgentData) {
                hints = await navigator.userAgentData.getHighEntropyValues(['platform', 'architecture']);
            }
        } catch {
            // No hints: the user agent string decides
        }
        const mine = TARGETS.find((t) => t.target === pickTarget(hints, navigator.userAgent, navigator.maxTouchPoints));
        const button = $('relay-download');
        if (mine) {
            button.href = downloadUrl(mine.target);
            button.textContent = `Download relay for ${mine.label}`;
        } else {
            button.href = downloadUrl(null);
            button.textContent = 'Download the relay';
        }
        const install = mine && installCommand(mine.target);
        if (install) {
            $('relay-install-cmd').textContent = install;
            $('relay-install-label').textContent = mine.target.includes('-windows-')
                ? 'Or install it from PowerShell:' : 'Or install it from a terminal:';
        } else {
            $('relay-install').hidden = true;
        }
        for (const id of ['relay-install', 'relay-build', 'relay-run']) {
            $(`${id}-copy`).addEventListener('click', async () => {
                const button = $(`${id}-copy`);
                try {
                    await navigator.clipboard.writeText($(`${id}-cmd`).textContent);
                    button.textContent = 'Copied';
                } catch {
                    // No clipboard access: select the text so Ctrl+C copies it
                    getSelection().selectAllChildren($(`${id}-cmd`));
                    button.textContent = 'Press Ctrl+C';
                }
                setTimeout(() => { button.textContent = 'Copy'; }, 1500);
            });
        }
        const list = $('relay-other-list');
        list.replaceChildren(...TARGETS.filter((t) => t !== mine).map((t) => {
            const a = document.createElement('a');
            a.href = downloadUrl(t.target);
            a.textContent = t.label;
            const li = document.createElement('li');
            li.append(a);
            return li;
        }));
    }

    function showRelayState(state) {
        if (!relayOn || !state) return;
        for (const r of state.refused) {
            const target = `${r.host}:${r.port}${r.udp ? ' (UDP)' : ''}`;
            const key = `${target} ${r.reason}`;
            if (relayShown.has(key)) continue;
            relayShown.add(key);
            terminal.writeln(`\x1b[33m[Network] The relay refused ${target}: ${r.reason}\x1b[0m`);
            if (r.reason === 'no public address' && !relayShown.has('private-hint')) {
                relayShown.add('private-hint');
                terminal.writeln(`\x1b[33m[Network] To reach this computer or your network, start the relay with: ${relayCommand(' --allow-private')}\x1b[0m`);
            }
            if (r.reason === 'token required' && !relayShown.has('token-hint')) {
                relayShown.add('token-hint');
                terminal.writeln('\x1b[33m[Network] The relay has another token. Start it with the command in the Network panel.\x1b[0m');
            }
        }
        if (state.unreachable) {
            netNote(`Cannot reach the relay at <code>${escapeHtml($('net-url').value)}</code>. Start the relay with the command above, and check the URL.`, true);
        } else if (state.connected) {
            let host = '127.0.0.1';
            try {
                host = new URL($('net-url').value).hostname;
            } catch {
                // Keep the default relay host
            }
            const forwards = (state.forwards || []).map((f) => {
                const addr = escapeHtml(`${host}:${f.host_port}`);
                return `<a href="http://${addr}/" target="_blank" rel="noopener">${addr}</a> → firmware port ${f.guest_port}`;
            });
            const forwarded = forwards.length ? ` Forwards: ${forwards.join(', ')}.` : '';
            netNote(`Connected. ${state.flows} open connection${state.flows === 1 ? '' : 's'} through the relay.${forwarded}`);
        } else {
            netNote('Waiting for the firmware\'s first connection.');
        }
    }

    function escapeHtml(text) {
        return text.replace(/[&<>"']/g, (c) => `&#${c.charCodeAt(0)};`);
    }

    function stopRelay() {
        if (relayWait) {
            relayWait();
            setNetButton(false);
            showRelayHelp();
            return;
        }
        relayOn = false;
        worker.postMessage({ type: 'relay_set', url: '' });
        terminal.writeln('\x1b[33m[Network] Relay off\x1b[0m');
        setNetButton(false);
        showRelayHelp();
    }

    // The relay's `/version` reply, or null when the relay does not answer
    async function probeRelay(url) {
        try {
            const u = new URL(url);
            u.protocol = u.protocol === 'wss:' ? 'https:' : u.protocol === 'ws:' ? 'http:' : u.protocol;
            u.pathname = '/version';
            const res = await fetch(u, { signal: AbortSignal.timeout(RELAY_POLL_MS) });
            return res.ok ? await res.json() : null;
        } catch {
            return null;
        }
    }

    // Asks the relay until it answers with this token, then calls `connect`; returns a cancel function
    function waitForRelay(url, ownToken, connect) {
        let stopped = false;
        let warned = false;
        const until = Date.now() + RELAY_WAIT_MS;
        const ask = async () => {
            if (stopped) return;
            const reply = await probeRelay(url);
            if (stopped) return;
            if (reply && reply.token !== false) {
                stopped = true;
                connect(reply);
                return;
            }
            if (Date.now() > until) {
                stopped = true;
                relayWait = null;
                setNetButton(false);
                netNote('The relay did not answer. Start it with the command above, then click Connect.', true);
                return;
            }
            if (reply && !warned) {
                warned = true;
                netNote(ownToken
                    ? 'The relay that runs has another token than the Relay URL. Paste the URL that the relay printed, or remove <code>?token=…</code> from the Relay URL and start the relay with the command above.'
                    : 'The relay that runs has another token. Stop it, then start it with the command above.', true);
            }
            setTimeout(ask, RELAY_POLL_MS);
        };
        ask();
        return () => {
            stopped = true;
            relayWait = null;
        };
    }

    // Warns when the relay's MAJOR is not the one this page was built for
    function checkRelayVersion(url, reply) {
        const { RELAY_VERSION, compatible } = window.RelayDownload;
        let found = reply && reply.version;
        if (!found || compatible(found)) return;
        // The reply is the relay's to write: only a version shape reaches the terminal
        if (!/^\d+\.\d+\.\d+(-[0-9A-Za-z.]+)?$/.test(String(found))) found = 'unknown';
        const need = `${RELAY_VERSION.split('.')[0]}.x`;
        terminal.writeln(`\x1b[33m[Network] The relay at ${url} is version ${found}; this page needs ${need}. Install it again from the Network panel.\x1b[0m`);
        netNote(`The relay is version ${escapeHtml(String(found))}; this page needs ${need}. Install it again.`, true);
    }

    function wireNetwork() {
        let saved = null;
        try {
            saved = localStorage.getItem(RELAY_URL_KEY);
        } catch {
            // Storage blocked: keep the default URL
        }
        $('net-url').value = saved || RELAY_URL;
        let token = null;
        try {
            token = localStorage.getItem(RELAY_TOKEN_KEY);
        } catch {
            // Storage blocked: a new token for this page
        }
        setRelayToken(token && /^[A-Za-z0-9_-]{16,128}$/.test(token) ? token : newRelayToken());
        $('relay-new-token').addEventListener('click', () => setRelayToken(newRelayToken()));
        showRelayHelp();
        wireRelayDownloads();
        $('net-btn').addEventListener('click', () => {
            const url = $('net-url').value.trim() || RELAY_URL;
            $('net-url').value = url;
            if (relayOn || relayWait) {
                stopRelay();
                return;
            }
            if (!/^(wss?|https?):\/\//i.test(url)) {
                netNote('The relay URL must start with <code>ws://</code>, <code>wss://</code>, <code>http://</code> or <code>https://</code>.', true);
                return;
            }
            if (!reachableFromPage(url)) {
                netNote('From an HTTPS page, use a <code>wss://</code> URL or a relay on this computer (<code>ws://127.0.0.1</code>).', true);
                return;
            }
            const shown = withoutToken(url);
            try {
                // A pasted token changes when the relay starts again, so the page keeps only the address
                localStorage.setItem(RELAY_URL_KEY, shown);
            } catch {
                // Storage blocked: the URL lasts for this page only
            }
            const connectUrl = relayConnectUrl(url);
            const ownToken = connectUrl === url && /[?&]token=/.test(url);
            setNetButton(true, 'Cancel');
            netNote('Waiting for the relay. Start it with the command above; the page connects when it answers.');
            relayWait = waitForRelay(connectUrl, ownToken, (reply) => {
                relayWait = null;
                relayOn = true;
                relayShown = new Set();
                worker.postMessage({ type: 'relay_set', url: connectUrl });
                checkRelayVersion(shown, reply);
                terminal.writeln(`\x1b[32m[Network] Relay on: ${shown}\x1b[0m`);
                setNetButton(true);
                netNote('Waiting for the firmware\'s first connection.');
            });
        });
    }

    function setStatus(state, text) {
        $('status-pill').dataset.state = state;
        $('status-text').textContent = text;
    }

    function updateRomBtnLabel() {
        const btn = $('rom-btn');
        if (!btn) return;
        if (romFilename) {
            btn.textContent = 'Custom: ' + romFilename;
        } else {
            const chip = $('chip-select').value;
            btn.textContent = ROM_DEFAULTS[chip] || 'Select ROM...';
        }
    }

    // --- Terminal ---
    function initTerminal() {
        terminal = new Terminal({
            theme: {
                background: '#0e0e10',
                foreground: '#ececea',
                cursor: '#ff7a1a',
                cursorAccent: '#0e0e10',
                selectionBackground: 'rgba(255, 122, 26, 0.3)',
                black: '#1c1c21', brightBlack: '#5c5c66',
                red: '#ff5c5c', brightRed: '#ff7b7b',
                green: '#49d49a', brightGreen: '#6ee7b7',
                yellow: '#f5c04a', brightYellow: '#ffd57a',
                blue: '#6ea8fe', brightBlue: '#9cc2ff',
                magenta: '#d48cff', brightMagenta: '#e3b0ff',
                cyan: '#4cd3e0', brightCyan: '#7fe3ee',
                white: '#ececea', brightWhite: '#ffffff',
            },
            fontFamily: "'JetBrains Mono', 'SF Mono', Menlo, Consolas, 'Liberation Mono', monospace",
            fontSize: 13,
            lineHeight: 1.15,
            convertEol: true,
            cursorBlink: true,
            scrollback: 10000,
        });
        fitAddon = new FitAddon.FitAddon();
        terminal.loadAddon(fitAddon);
        terminal.open($('terminal-container'));
        fitAddon.fit();

        // Handle terminal input -> UART RX
        terminal.onData(data => {
            if (worker && firmwareLoaded) {
                const encoder = new TextEncoder();
                worker.postMessage({
                    type: 'uart_input',
                    data: Array.from(encoder.encode(data)),
                });
            }
        });

        window.addEventListener('resize', () => {
            if (fitAddon) fitAddon.fit();
            drawChart();
        });

        terminal.writeln('\x1b[1;33m╔══════════════════════════════════════╗');
        terminal.writeln('║   ESP-EMU ESP32 Emulator v1.4.0      ║');
        terminal.writeln('║   Load a firmware .bin to begin      ║');
        terminal.writeln('╚══════════════════════════════════════╝\x1b[0m');
        terminal.writeln('');
    }

    function uartOut(text) {
        terminal.write(text);
        uartBytes += text.length;
        $('uart-count').textContent = formatBytes(uartBytes);
    }

    function formatBytes(n) {
        if (n < 1024) return `${n} B`;
        if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
        return `${(n / 1048576).toFixed(2)} MiB`;
    }

    function formatCycles(n) {
        if (n < 1e6) return Math.floor(n).toLocaleString();
        if (n < 1e9) return `${(n / 1e6).toFixed(2)} M`;
        return `${(n / 1e9).toFixed(3)} G`;
    }

    // --- Performance tiles + sparkline ---
    const CHART_WINDOW_MS = 30000;
    const samples = []; // { t: wall ms, mips, cycles }
    let hoverX = null;

    function recordStatus(msg) {
        const t = msg.now || performance.now();
        const mips = parseFloat(msg.mips);
        samples.push({ t, mips: Number.isFinite(mips) ? mips : 0, cycles: msg.cycles });
        while (samples.length && samples[0].t < t - CHART_WINDOW_MS) samples.shift();

        $('mips-display').textContent = `${msg.mips} MIPS`;
        $('cycle-display').textContent = `${formatCycles(msg.cycles)} cycles`;
        $('tile-mips').innerHTML = `${msg.mips}<small>MIPS</small>`;
        $('tile-cycles').textContent = formatCycles(msg.cycles);
        updateTimeTiles(msg.cycles);

        // Emulated-vs-wall ratio over the last ~2 s of samples. A live figure:
        // about 1 while the firmware idles, since the worker paces emulated
        // time to the host clock, and below 1 in compute-bound stretches.
        let i = samples.length - 1;
        while (i > 0 && samples[i - 1].t > t - 2000) i--;
        const first = samples[i], last = samples[samples.length - 1];
        const wallMs = last.t - first.t;
        if (wallMs > 200 && machine.cyclesPerUs > 0) {
            const emuMs = (last.cycles - first.cycles) / machine.cyclesPerUs / 1000;
            const ratio = emuMs / wallMs;
            $('tile-ratio').innerHTML = `${ratio >= 10 ? ratio.toFixed(0) : ratio.toFixed(2)}<small>×</small>`;
        }
        drawChart();
    }

    function updateTimeTiles(cycles) {
        const secs = machine.cyclesPerUs > 0 ? cycles / machine.cyclesPerUs / 1e6 : 0;
        $('tile-time').innerHTML = `${secs.toFixed(3)}<small>s</small>`;
    }

    function drawChart() {
        const canvas = $('mips-chart');
        if (!canvas) return;
        const dpr = window.devicePixelRatio || 1;
        const cssW = canvas.clientWidth || 300, cssH = 64;
        if (canvas.width !== Math.round(cssW * dpr) || canvas.height !== Math.round(cssH * dpr)) {
            canvas.width = Math.round(cssW * dpr);
            canvas.height = Math.round(cssH * dpr);
        }
        const ctx = canvas.getContext('2d');
        ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
        ctx.clearRect(0, 0, cssW, cssH);

        const styles = getComputedStyle(document.documentElement);
        const accent = styles.getPropertyValue('--accent').trim();
        const grid = styles.getPropertyValue('--border').trim();

        const padX = 6, padTop = 8, padBottom = 6;
        const plotW = cssW - padX * 2, plotH = cssH - padTop - padBottom;

        // Recessive gridlines at 1/3 and 2/3.
        ctx.strokeStyle = grid;
        ctx.lineWidth = 1;
        for (const f of [1 / 3, 2 / 3]) {
            const y = padTop + plotH * f + 0.5;
            ctx.beginPath(); ctx.moveTo(padX, y); ctx.lineTo(cssW - padX, y); ctx.stroke();
        }

        if (samples.length < 2) { $('chart-max').textContent = ''; return; }
        const now = samples[samples.length - 1].t;
        const t0 = now - CHART_WINDOW_MS;
        let max = 0;
        for (const s of samples) if (s.mips > max) max = s.mips;
        max = Math.max(1, max * 1.1);
        $('chart-max').textContent = `peak ${(max / 1.1).toFixed(1)}`;

        const px = (t) => padX + ((t - t0) / CHART_WINDOW_MS) * plotW;
        const py = (v) => padTop + plotH - (v / max) * plotH;

        // Area fill under the line, then the 2px line on top.
        ctx.beginPath();
        ctx.moveTo(px(samples[0].t), py(0));
        for (const s of samples) ctx.lineTo(px(s.t), py(s.mips));
        ctx.lineTo(px(now), py(0));
        ctx.closePath();
        const fill = ctx.createLinearGradient(0, padTop, 0, padTop + plotH);
        fill.addColorStop(0, 'rgba(255, 122, 26, 0.35)');
        fill.addColorStop(1, 'rgba(255, 122, 26, 0.02)');
        ctx.fillStyle = fill;
        ctx.fill();

        ctx.beginPath();
        for (let i = 0; i < samples.length; i++) {
            const s = samples[i];
            if (i === 0) ctx.moveTo(px(s.t), py(s.mips)); else ctx.lineTo(px(s.t), py(s.mips));
        }
        ctx.strokeStyle = accent;
        ctx.lineWidth = 2;
        ctx.lineJoin = 'round';
        ctx.stroke();

        // Hover crosshair + tooltip.
        const tip = $('chart-tip');
        if (hoverX != null) {
            const tHover = t0 + ((hoverX - padX) / plotW) * CHART_WINDOW_MS;
            let best = samples[0];
            for (const s of samples) if (Math.abs(s.t - tHover) < Math.abs(best.t - tHover)) best = s;
            const x = px(best.t), y = py(best.mips);
            ctx.strokeStyle = 'rgba(236, 236, 234, 0.35)';
            ctx.lineWidth = 1;
            ctx.beginPath(); ctx.moveTo(x + 0.5, padTop); ctx.lineTo(x + 0.5, padTop + plotH); ctx.stroke();
            ctx.fillStyle = accent;
            ctx.beginPath(); ctx.arc(x, y, 4, 0, Math.PI * 2); ctx.fill();
            ctx.strokeStyle = '#1c1c21'; ctx.lineWidth = 2; ctx.stroke();
            tip.textContent = `${best.mips.toFixed(1)} MIPS · ${((now - best.t) / 1000).toFixed(1)} s ago`;
            tip.style.display = 'block';
            const tipW = tip.offsetWidth;
            tip.style.left = `${Math.min(Math.max(0, x - tipW / 2), cssW - tipW)}px`;
        } else {
            tip.style.display = 'none';
        }
    }

    function initChart() {
        const canvas = $('mips-chart');
        canvas.addEventListener('mousemove', (e) => {
            hoverX = e.offsetX;
            drawChart();
        });
        canvas.addEventListener('mouseleave', () => { hoverX = null; drawChart(); });
        drawChart();
    }

    // --- Cores ---
    function renderCores(pcs) {
        const box = $('cores');
        box.innerHTML = '';
        const total = (machine.chip === 'esp32' || machine.chip === 'esp32p4' || machine.chip === 'esp32s3' || machine.chip === 'esp32s31') ? 2 : 1;
        for (let h = 0; h < total; h++) {
            const el = document.createElement('div');
            const live = h < pcs.length;
            el.className = 'core' + (live ? '' : ' idle');
            el.innerHTML = `<div class="k"><span>Core ${h}</span><span>${live ? 'running' : 'held in reset'}</span></div>` +
                           `<div class="v">pc 0x${live ? hex8(pcs[h]) : '--------'}</div>`;
            box.appendChild(el);
        }
    }

    // --- GPIO ---
    let gpioPins = [];        // DOM nodes indexed by pin
    let gpioInputLevels = []; // what we drive on input pins (default high: pull-up)

    function initGpioPanel() {
        const grid = $('gpio-grid');
        grid.innerHTML = '';
        gpioPins = [];
        const count = GPIO_COUNT[machine.chip] || 32;
        const absent = GPIO_ABSENT[machine.chip] || new Set();
        $('gpio-count').textContent = `${count - absent.size} pins`;
        gpioInputLevels = new Array(count).fill(true);
        for (let i = 0; i < count; i++) {
            const pin = document.createElement('div');
            pin.className = 'gpio-pin in high' + (absent.has(i) ? ' absent' : '');
            pin.textContent = i;
            pin.title = `GPIO${i} — input, high (pull-up)`;
            pin.addEventListener('click', () => toggleGpioInput(i));
            grid.appendChild(pin);
            gpioPins.push(pin);
        }
    }

    function toggleGpioInput(pin) {
        const el = gpioPins[pin];
        if (!el || el.classList.contains('out') || !worker || !firmwareLoaded) return;
        gpioInputLevels[pin] = !gpioInputLevels[pin];
        worker.postMessage({ type: 'gpio_input', pin, high: gpioInputLevels[pin] });
        paintGpioPin(pin, false, gpioInputLevels[pin]);
    }

    function paintGpioPin(i, isOut, high) {
        const el = gpioPins[i];
        if (!el) return;
        el.classList.toggle('out', isOut);
        el.classList.toggle('in', !isOut);
        el.classList.toggle('high', high);
        el.classList.toggle('low', !high);
        el.title = isOut
            ? `GPIO${i} — output, driven ${high ? 'high' : 'low'} by firmware`
            : `GPIO${i} — input, ${high ? 'high' : 'low'} (click to toggle)`;
    }

    function updateGpio(state) {
        // state = [out_lo, out_hi, enable_lo, enable_hi]
        for (let i = 0; i < gpioPins.length; i++) {
            const word = i < 32 ? 0 : 1, bit = i & 31;
            const isOut = ((state[2 + word] >>> bit) & 1) === 1;
            const high = isOut ? ((state[word] >>> bit) & 1) === 1 : gpioInputLevels[i];
            paintGpioPin(i, isOut, high);
        }
    }

    // --- Registers ---
    let regCells = [];
    let lastRegs = null;

    function initRegTable() {
        const table = $('reg-table');
        table.innerHTML = '';
        regCells = [];
        lastRegs = null;
        const tbody = document.createElement('tbody');
        const cell = (name) => {
            const td = document.createElement('td');
            td.className = 'val';
            td.textContent = '00000000';
            regCells.push(td);
            const nameTd = document.createElement('td');
            nameTd.className = 'name';
            nameTd.textContent = name;
            return [nameTd, td];
        };
        const addRow = (names, sep) => {
            const tr = document.createElement('tr');
            if (sep) tr.className = 'sep';
            for (const n of names) {
                if (n == null) { tr.appendChild(document.createElement('td')); tr.appendChild(document.createElement('td')); continue; }
                for (const td of cell(n)) tr.appendChild(td);
            }
            tbody.appendChild(tr);
        };

        if (machine.isXtensa) {
            $('isa-tag').textContent = 'Xtensa LX7';
            $('reg-tag').textContent = 'core 0 · window';
            for (let i = 0; i < 8; i++) {
                const a = XT_WINDOW_NAMES[i], b = XT_WINDOW_NAMES[i + 8];
                const label = (n) => XT_WINDOW_ROLES[n] ? `${n} (${XT_WINDOW_ROLES[n]})` : n;
                addRow([label(a), label(b)]);
            }
            for (let i = 0; i < XT_SPECIAL_NAMES.length; i += 2) {
                addRow([XT_SPECIAL_NAMES[i], XT_SPECIAL_NAMES[i + 1] ?? null], i === 0);
            }
        } else {
            $('isa-tag').textContent = machine.chip === 'esp32p4' || machine.chip === 'esp32s31' ? 'RV32IMAFC' : 'RV32IMAC';
            $('reg-tag').textContent = 'hart 0';
            for (let i = 0; i < 16; i++) {
                addRow([`x${i} (${RV_REG_NAMES[i]})`, `x${i + 16} (${RV_REG_NAMES[i + 16]})`]);
            }
        }
        table.appendChild(tbody);
    }

    function updateRegisters(regs) {
        // Cells were pushed row by row (left, right); map register index to
        // the cell holding it.
        const order = cellOrder(regs.length);
        for (let k = 0; k < order.length; k++) {
            const idx = order[k];
            const td = regCells[k];
            if (!td || idx == null || idx >= regs.length) continue;
            const text = hex8(regs[idx]);
            const changed = lastRegs && lastRegs[idx] !== regs[idx];
            if (td.textContent !== text) td.textContent = text;
            if (changed) {
                td.classList.remove('changed');
                void td.offsetWidth; // restart the fade
                td.classList.add('changed');
                setTimeout(() => td.classList.remove('changed'), 50);
            }
        }
        lastRegs = regs.slice();
    }

    // Register index at each cell position, matching initRegTable's layout.
    function cellOrder(n) {
        const out = [];
        if (machine.isXtensa) {
            for (let i = 0; i < 8; i++) out.push(i, i + 8);
            for (let i = 16; i < n; i++) out.push(i);
        } else {
            for (let i = 0; i < 16; i++) out.push(i, i + 16);
        }
        return out;
    }

    // --- Memory inspector ---
    function parseAddr(text) {
        // Hex, with or without a 0x prefix.
        const t = text.trim().replace(/_/g, '').replace(/^0x/i, '');
        if (!/^[0-9a-f]{1,8}$/i.test(t)) return null;
        return parseInt(t, 16) >>> 0;
    }

    function renderMem(addr, bytes) {
        const out = [];
        for (let off = 0; off < bytes.length; off += 16) {
            const row = bytes.slice(off, off + 16);
            let hexs = '', ascii = '';
            for (let i = 0; i < 16; i++) {
                if (i < row.length) {
                    const b = row[i];
                    const h = b.toString(16).padStart(2, '0');
                    hexs += (b === 0 ? `<span class="zero">${h}</span>` : h) + (i === 7 ? '  ' : ' ');
                    ascii += b >= 0x20 && b < 0x7f ? String.fromCharCode(b).replace(/[<&]/g, c => c === '<' ? '&lt;' : '&amp;') : '.';
                } else {
                    hexs += '   ' + (i === 7 ? ' ' : '');
                }
            }
            out.push(`<span class="addr">${hex8(addr + off)}</span>  ${hexs} <span class="ascii">|${ascii}|</span>`);
        }
        $('mem-display').innerHTML = out.join('\n');
    }

    function memRequest() {
        const addr = parseAddr($('mem-addr').value);
        const len = parseInt($('mem-len').value, 10);
        if (addr == null) {
            $('mem-display').innerHTML = '<span class="empty">Enter a hex address, e.g. 0x3FC80000.</span>';
            return null;
        }
        return { addr, len };
    }

    function pushMemWatch() {
        if (!worker) return;
        const req = $('mem-follow').checked ? memRequest() : null;
        worker.postMessage({ type: 'mem_watch', addr: req ? req.addr : null, len: req ? req.len : 0 });
    }

    // --- Worker ---
    function applyMachineInfo(msg) {
        machine = {
            chip: msg.chip || machine.chip,
            isXtensa: !!msg.isXtensa,
            numHarts: msg.numHarts || 1,
            cyclesPerUs: msg.cyclesPerUs || machine.cyclesPerUs,
        };
    }

    function initWorker() {
        terminal.writeln('\x1b[90m[System] Initializing WASM module...\x1b[0m');

        try {
            worker = new Worker('worker.js', { type: 'module' });
        } catch (e) {
            terminal.writeln(`\x1b[31m[Error] Failed to create worker: ${e.message}\x1b[0m`);
            terminal.writeln('\x1b[31m[Error] Make sure you are serving via HTTP (not file://)\x1b[0m');
            return;
        }

        worker.onerror = function(e) {
            terminal.writeln(`\x1b[31m[Error] Worker failed: ${e.message || e}\x1b[0m`);
            terminal.writeln('\x1b[31m[Error] Check browser console (F12) for details\x1b[0m');
        };

        worker.onmessage = function(e) {
            const msg = e.data;
            switch (msg.type) {
                case 'ready':
                    terminal.writeln('\x1b[32m[System] WASM module loaded\x1b[0m');
                    break;

                case 'loaded':
                    applyMachineInfo(msg);
                    firmwareLoaded = true;
                    samples.length = 0;
                    initRegTable();
                    initGpioPanel();
                    renderCores([msg.pc]);
                    updateTimeTiles(0);
                    updateButtons();
                    if (sdCard) showSdState(msg.sdCard);
                    terminal.writeln(`\x1b[32m[System] Firmware loaded, PC=0x${msg.pc.toString(16)}\x1b[0m`);
                    terminal.writeln('');
                    setStatus('ready', 'Ready');
                    break;

                case 'uart_output':
                    uartOut(msg.data);
                    break;

                case 'status':
                    recordStatus(msg);
                    break;

                case 'snapshot':
                    updateRegisters(msg.regs);
                    renderCores(msg.pcs);
                    updateGpio(msg.gpio);
                    if (msg.mem) renderMem(msg.mem.addr, msg.mem.bytes);
                    break;

                case 'mem':
                    renderMem(msg.addr, msg.bytes);
                    break;

                case 'step':
                    if (msg.output) uartOut(msg.output);
                    $('cycle-display').textContent = `${formatCycles(msg.cycles)} cycles`;
                    $('tile-cycles').textContent = formatCycles(msg.cycles);
                    updateTimeTiles(msg.cycles);
                    break;

                case 'fault':
                    // The machine stays stopped until a reset
                    terminal.writeln(`\x1b[31m[Fault] ${msg.report.trimEnd().replace(/\n/g, '\r\n')}\x1b[0m`);
                    terminal.writeln('\x1b[33m[System] Stopped. Reset to run again.\x1b[0m');
                    isRunning = false;
                    updateButtons();
                    break;

                case 'restarted':
                    if (msg.numHarts) applyMachineInfo({ ...machine, ...msg });
                    terminal.writeln('\x1b[33m[System] Software restart (esp_restart)\x1b[0m');
                    break;

                case 'reset':
                    terminal.clear();
                    isRunning = false;
                    samples.length = 0;
                    drawChart();
                    if (msg.reloaded) {
                        applyMachineInfo({ ...machine, ...msg });
                        terminal.writeln('\x1b[33m[System] Emulator reset\x1b[0m');
                        terminal.writeln(`\x1b[32m[System] Firmware reloaded, PC=0x${msg.pc.toString(16)}\x1b[0m`);
                        firmwareLoaded = true;
                        renderCores([msg.pc]);
                        updateTimeTiles(0);
                        setStatus('ready', 'Ready');
                    } else {
                        terminal.writeln('\x1b[33m[System] Emulator reset (no firmware)\x1b[0m');
                        firmwareLoaded = false;
                        setStatus('idle', 'Reset');
                    }
                    updateButtons();
                    break;

                case 'sd_image':
                    saveSdImage(msg.data);
                    break;

                case 'relay_state':
                    showRelayState(msg.state);
                    break;

                case 'relay_failed':
                    relayOn = false;
                    setNetButton(false);
                    showRelayHelp();
                    break;

                case 'error':
                    terminal.writeln(`\x1b[31m[Error] ${msg.message}\x1b[0m`);
                    break;
            }
        };

        worker.postMessage({ type: 'init', wasmUrl: './pkg/esp_emu.js' });
    }

    // --- Controls ---
    function updateButtons() {
        $('run-btn').disabled = !firmwareLoaded || isRunning;
        $('pause-btn').disabled = !isRunning;
        $('step-btn').disabled = !firmwareLoaded || isRunning;
        $('reset-btn').disabled = !firmwareLoaded;
    }

    async function loadFirmwareFile(file) {
        if (!file) return;
        const chip = $('chip-select').value;
        const buffer = await file.arrayBuffer();
        terminal.writeln(`\x1b[36m[System] Loading ${file.name} (${buffer.byteLength} bytes) for ${chip}...\x1b[0m`);
        $('fw-name').textContent = `${file.name} · ${formatBytes(buffer.byteLength)}`;
        $('fw-drop-text').innerHTML = '<strong>Replace</strong> with another .bin or .hex';

        if (isRunning) {
            isRunning = false;
            worker.postMessage({ type: 'stop' });
        }
        uartBytes = 0;
        $('uart-count').textContent = '0 B';

        const transferList = [buffer];
        const msg = {
            type: 'load',
            chip: chip,
            firmware: buffer,
            ssid: $('wifi-ssid').value,
            password: $('wifi-password').value,
        };
        if (romData) {
            const romCopy = romData.slice(0);
            msg.rom = romCopy;
            transferList.push(romCopy);
        }
        if (sdCard) {
            // A copy: each load starts from the card as picked, as it does from the flash image.
            const image = sdCard.bytes.slice(0);
            msg.sd = { image, options: $('sd-options').value.replace(/\s+/g, '') };
            transferList.push(image);
        }
        lastFirmware = file;
        if (worker) {
            worker.postMessage(msg, transferList);
        }
    }

    // The card goes in as the firmware loads, so a new card loads the firmware
    // again. Run waits for that load: a run started before it would be stopped.
    function setSdCard(name, bytes) {
        sdCard = { name, bytes };
        $('sd-btn').textContent = `${name} · ${formatBytes(bytes.byteLength)}`;
        showSdState(null);
        if (lastFirmware) {
            firmwareLoaded = false;
            updateButtons();
            loadFirmwareFile(lastFirmware);
        }
    }

    // `inserted`: null until a load, then whether that load put the card in.
    function showSdState(inserted) {
        const note = $('sd-note');
        $('sd-save-btn').disabled = inserted !== true;
        note.classList.toggle('warn', inserted === false);
        if (inserted === null) {
            note.textContent = 'The card goes in when the firmware loads.';
        } else if (inserted) {
            note.textContent = 'In. Reset keeps what the firmware wrote; loading the firmware again starts from the image as picked.';
        } else {
            note.textContent = 'Not in: the console says why. Options apply when the card goes in: set them, then pick the card again.';
        }
    }

    function saveSdImage(bytes) {
        const a = document.createElement('a');
        a.href = URL.createObjectURL(new Blob([bytes]));
        a.download = sdCard ? sdCard.name : 'sdcard.img';
        a.click();
        setTimeout(() => URL.revokeObjectURL(a.href), 60000);
    }

    function setupDropTargets() {
        const targets = [$('fw-drop'), $('terminal-container')];
        for (const el of targets) {
            el.addEventListener('dragover', (e) => { e.preventDefault(); el.classList.add('over'); });
            el.addEventListener('dragleave', () => el.classList.remove('over'));
            el.addEventListener('drop', (e) => {
                e.preventDefault();
                el.classList.remove('over');
                const file = e.dataTransfer.files && e.dataTransfer.files[0];
                if (file) loadFirmwareFile(file);
            });
        }
    }

    function setupControls() {
        // ROM ELF upload (optional — overrides the chip's embedded default)
        $('rom-file').addEventListener('change', async (e) => {
            const file = e.target.files[0];
            if (!file) return;
            romData = await file.arrayBuffer();
            romFilename = file.name;
            terminal.writeln(`\x1b[36m[System] ROM ELF override loaded: ${file.name} (${romData.byteLength} bytes)\x1b[0m`);
            updateRomBtnLabel();
        });

        // Reflect the embedded default in the ROM button when the chip changes.
        $('chip-select').addEventListener('change', updateRomBtnLabel);
        updateRomBtnLabel();

        $('firmware-file').addEventListener('change', (e) => {
            const file = e.target.files[0];
            // Cleared, so picking the same file again loads it again.
            e.target.value = '';
            loadFirmwareFile(file);
        });
        setupDropTargets();

        // SD card: an image or a blank card, its --sd options, and the image saved back.
        $('sd-file').addEventListener('change', async (e) => {
            const file = e.target.files[0];
            // Cleared, so picking the same image again puts it in again.
            e.target.value = '';
            if (file) setSdCard(file.name, await file.arrayBuffer());
        });
        $('sd-blank-btn').addEventListener('click', () => setSdCard('sdcard.img', new ArrayBuffer(16 << 20)));
        $('sd-save-btn').addEventListener('click', () => worker.postMessage({ type: 'sd_save' }));

        $('run-btn').addEventListener('click', () => {
            isRunning = true;
            updateButtons();
            worker.postMessage({ type: 'start' });
            setStatus('running', 'Running');
            pushMemWatch();
        });

        $('pause-btn').addEventListener('click', () => {
            isRunning = false;
            updateButtons();
            worker.postMessage({ type: 'stop' });
            setStatus('paused', 'Paused');
        });

        $('step-btn').addEventListener('click', () => {
            worker.postMessage({ type: 'step' });
        });

        $('reset-btn').addEventListener('click', () => {
            const chip = $('chip-select').value;
            worker.postMessage({ type: 'reset', chip: chip });
        });

        $('clear-btn').addEventListener('click', () => terminal.clear());

        // Network: the relay (esp-emu-relay)
        wireNetwork();

        // Memory inspector
        const readMem = () => {
            const req = memRequest();
            if (req && worker && firmwareLoaded) worker.postMessage({ type: 'read_mem', addr: req.addr, len: req.len });
            pushMemWatch();
        };
        $('mem-read-btn').addEventListener('click', readMem);
        $('mem-addr').addEventListener('keydown', (e) => { if (e.key === 'Enter') readMem(); });
        $('mem-len').addEventListener('change', readMem);
        $('mem-follow').addEventListener('change', pushMemWatch);
    }

    // --- Init ---
    document.addEventListener('DOMContentLoaded', () => {
        initTerminal();
        initChart();
        initGpioPanel();
        initRegTable();
        renderCores([]);
        setupControls();
        initWorker();
    });
})();
