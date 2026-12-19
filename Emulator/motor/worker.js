// Web Worker running the emulation loop
// Communicates with main thread via postMessage

let wasm = null;
let emulator = null;
let running = false;
let batchSize = 50000;
let pendingLoad = null;
let httpFlow = null;
let httpRequestId;
let bridgeDashboard = false;
const profilePrompt = 'SolarEdge: emulatorprofil?';
const profileReply = new TextEncoder().encode('ESP32-EMU/1\n');
let profilePending = false;
let uartTail = '';
const dataFlows = new Map();
const MODBUS_REQUEST_SIZE = 12;

function sendEmulatorProfile(output) {
    if (!profilePending || !output) return;
    const text = uartTail + output;
    if (text.includes(profilePrompt)) {
        emulator.uart_input(profileReply);
        profilePending = false;
    }
    uartTail = text.slice(-profilePrompt.length);
}

function closeDataFlow(id) {
    dataFlows.get(id)?.controller.abort();
    dataFlows.delete(id);
}

async function requestModbus(id, flow) {
    try {
        const reply = await fetch('/modbus/live', {
            method: 'POST',
            headers: {'Content-Type': 'application/octet-stream', 'X-Emulator-Modbus': 'read'},
            body: flow.request,
            signal: flow.controller.signal,
        });
        if (!reply.ok) {
            throw new Error(reply.status === 502 ? await reply.text() : `Modbus-bryggan svarade med HTTP ${reply.status}.`);
        }
        const response = new Uint8Array(await reply.arrayBuffer());
        if (dataFlows.get(id) !== flow) return;
        emulator.net_tcp_send(id, response);
        const message = response[7] === 0x83 ? 'Växelriktaren svarade med en Modbus-felkod.'
            : 'Modbus-svar mottaget.';
        postMessage({type: 'modbus_status', message});
    } catch (error) {
        if (dataFlows.get(id) !== flow) return;
        closeDataFlow(id);
        postMessage({type: 'modbus_status', message: error.message || 'Modbus-anslutningen bröts.'});
        try {
            emulator.net_tcp_close(id, true);
        } catch {
            // The guest may already have timed out and closed this connection.
        }
    }
}

async function requestDashboardData(id, flow, resource) {
    let status = '502 Bad Gateway';
    let body = '';
    const solar = resource.startsWith('solar-');
    const news = resource === 'news';
    const p1 = resource === 'p1';
    const spot = resource === 'spot-prices' || resource === 'spot-prices-tomorrow';
    const gridEnergy = resource === 'grid-energy' || resource === 'grid-energy-v2';
    const energy = resource === 'battery' || gridEnergy;
    const label = spot ? 'Elpris' :
        {quote:'BTC-kurs', trend:'BTC 24 h', history:'BTC-historik', news:'Nyheter', p1:'P1'}[resource] || 'Solenergi';
    let message = `${label}: Webbläsaren kunde inte nå emulatorns databrygga.`;
    let day = spot ? new Intl.DateTimeFormat('sv-SE', {timeZone:'Europe/Stockholm'}).format(new Date()) : '';
    if (resource === 'spot-prices-tomorrow') {
        const [year, month, date] = day.split('-').map(Number);
        day = new Date(Date.UTC(year, month - 1, date + 1)).toISOString().slice(0, 10);
    }
    const path = spot ? `/api/energy/prices?from=${day}&to=${day}`
        : energy ? `/${gridEnergy ? 'grid-energy' : resource}/live` : p1 ? '/p1/live' : news ? '/news/live' : solar ? `/solar/${resource.slice(6)}/live`
        : resource === 'quote' ? '/bitcoin/live' : `/bitcoin/${resource}/live`;
    const headers = {'X-Emulator-Config': energy ? 'dashboard-energy' : p1 ? 'p1' : news ? 'news' : solar ? 'solar-energy' : 'bitcoin'};
    if (resource === 'grid-energy-v2') headers['X-Grid-Coverage'] = '2';
    try {
        const reply = await fetch(path, {headers, signal: flow.controller.signal});
        if (reply.ok) {
            body = await reply.text();
            if (spot) {
                const prices = JSON.parse(body);
                prices.now = Math.floor(Date.now() / 1000);
                body = JSON.stringify(prices);
            }
            status = '200 OK';
            if (spot) message = 'Kvartspriser mottagna.';
            else if (p1) message = 'P1: mätvärden mottagna.';
            else if (news) message = 'Nyhetsrubriker mottagna.';
            else if (resource === 'history') message = 'BTC: kurshistorik mottagen.';
            else if (resource === 'trend') message = 'BTC: 24-timmarsförändring mottagen.';
            else message = 'BTC: kurs från Coinbase mottagen.';
        } else {
            message = reply.status === 502 ? `${label}: ${await reply.text()}` : `${label}: Bryggan svarade med HTTP ${reply.status}.`;
        }
    } catch {
        // The guest handles failed lookups.
    }
    if (dataFlows.get(id) !== flow) return;
    const encoder = new TextEncoder();
    const length = encoder.encode(body).length;
    const contentType = (p1 || energy || spot) && status === '200 OK' ? 'Content-Type: application/json\r\n' : '';
    const response = `HTTP/1.0 ${status}\r\n${contentType}X-Data-Source: live\r\nContent-Length: ${length}\r\nConnection: close\r\n\r\n${body}`;
    try {
        emulator.net_tcp_send(id, encoder.encode(response));
        if (solar) {
            const period = resource.slice(6);
            if (status === '200 OK') {
                const values = body.split(',').slice(1).filter((_, i) => i % 2 === 0);
                const count = values.filter(value => Number(value) >= 0).length;
                message = period === 'today' ? (count ? 'Dagens solenergi mottagen.' : 'Dagens produktion saknas ännu.')
                    : `Solhistorik: ${count} av 9 avslutade dygn har värden.`;
            }
            postMessage({type: 'solar_energy_status', period, message, ok: status === '200 OK'});
        } else if (energy || spot) {
            if (status === '200 OK') postMessage({type: 'dashboard_energy_status'});
        } else if (p1) {
            postMessage({type: 'p1_status', message});
        } else if (news) {
            postMessage({type: 'news_status'});
        } else {
            postMessage({type: 'btc_status', message});
        }
    } catch {
        // The guest may already have timed out and closed this connection.
    }
}

function drainBrowserNetwork() {
    const bytes = emulator.net_event_drain();
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    for (let offset = 0; offset + 5 <= bytes.length;) {
        const end = offset + 4 + view.getUint32(offset, true);
        if (end > bytes.length || end < offset + 5) break;
        const type = bytes[offset + 4];
        if (end < offset + 9) {
            offset = end;
            continue;
        }
        const id = view.getUint32(offset + 5, true);
        if (type === 1) {
            // The test sketch uses 192.0.2.10 for both the inverter and the quote service.
            const port = bridgeDashboard && end === offset + 15 && view.getUint32(offset + 9) === 0xc000020a
                ? view.getUint16(offset + 13, true) : 0;
            const allowed = port === 1502 || port === 8080;
            if (allowed) dataFlows.set(id, {
                port, request: new Uint8Array(port === 1502 ? MODBUS_REQUEST_SIZE : 1024),
                received: 0, complete: false, controller: new AbortController(),
            });
            emulator.net_tcp_opened(id, Boolean(allowed));
        } else if (id === httpFlow && (type === 2 || type === 3)) {
            if (type === 2) {
                postMessage({type: 'http_data', id: httpRequestId, bytes: bytes.slice(offset + 9, end)});
            } else {
                httpFlow = null;
                postMessage({type: 'http_end', id: httpRequestId});
            }
        } else if (type === 2 && dataFlows.has(id)) {
            const flow = dataFlows.get(id);
            const chunk = bytes.subarray(offset + 9, end);
            if (flow.received + chunk.length > flow.request.length || flow.complete) {
                closeDataFlow(id);
                emulator.net_tcp_close(id, true);
            } else if (chunk.length) {
                flow.request.set(chunk, flow.received);
                flow.received += chunk.length;
                if (flow.port === 1502 && flow.received === MODBUS_REQUEST_SIZE) {
                    flow.complete = true;
                    requestModbus(id, flow);
                } else if (flow.port === 8080) {
                    const request = new TextDecoder().decode(flow.request.subarray(0, flow.received));
                    if (request.includes('\r\n\r\n')) {
                        const resource = /^GET \/(quote|trend|history|solar-today|solar-history|news|p1|battery|grid-energy(?:-v2)?|spot-prices(?:-tomorrow)?) HTTP\/1\.[01]\r\n/.exec(request)?.[1];
                        if (resource) {
                            flow.complete = true;
                            requestDashboardData(id, flow, resource);
                        } else {
                            closeDataFlow(id);
                            emulator.net_tcp_close(id, true);
                        }
                    }
                }
            }
        } else if (type === 3) {
            closeDataFlow(id);
        }
        offset = end;
    }
}
// The esp-emu-relay URL; each new emulator gets it again.
let relayUrl = '';
let lastRelayState = '';

// Live-view state: how often a snapshot (registers, GPIO, watched memory)
// goes to the page while running, and which memory window it follows.
const SNAPSHOT_INTERVAL_MS = 150;
let lastSnapshot = 0;
let memWatch = null; // { addr, len } or null

// Starts the next slice with no wait; a nested setTimeout(0) waits at least 4 ms.
const nextSlice = new MessageChannel();
nextSlice.port1.onmessage = () => runLoop();

// Global error handler — catches WASM panics and unhandled exceptions
self.onerror = function(msg, src, line, col, err) {
    postMessage({ type: 'error', message: `Worker error: ${msg}` });
};
self.onunhandledrejection = function(e) {
    postMessage({ type: 'error', message: `Worker promise rejected: ${e.reason}` });
};

// Import wasm module
async function initWasm(wasmUrl) {
    try {
        const { default: init, WasmEmulator } = await import(wasmUrl);
        await init();
        wasm = { WasmEmulator };
        postMessage({ type: 'ready' });

        // Process any load request that arrived while WASM was initializing
        if (pendingLoad) {
            const msg = pendingLoad;
            pendingLoad = null;
            handleLoad(msg);
        }
    } catch (e) {
        postMessage({ type: 'error', message: `Failed to init WASM: ${e.message}` });
    }
}

// What the page needs to know about the machine it is looking at.
function machineInfo() {
    return {
        pc: emulator.pc(),
        isXtensa: emulator.is_xtensa(),
        numHarts: emulator.num_harts(),
        cyclesPerUs: emulator.cycles_per_us(),
    };
}

function handleLoad(msg) {
    const chip = msg.chip || 'esp32c3';
    try {
        for (const id of dataFlows.keys()) closeDataFlow(id);
        bridgeDashboard = msg.bridgeDashboard === true;
        profilePending = bridgeDashboard;
        uartTail = '';
        if (emulator) emulator.free();
        emulator = null;
        emulator = new wasm.WasmEmulator(chip);
        if (chip === 'esp32s3') emulator.set_psram_size(8 * 1024 * 1024);
        lastRelayState = '';
        if (relayUrl) {
            emulator.net_set_relay(relayUrl);
        }
        if (msg.ssid) {
            const password = msg.password || '';
            emulator.set_wifi_auth(msg.ssid, password, password ? 'wpa2-psk' : 'open', 'both');
        }
        if (msg.rom) {
            emulator.load_rom_elf(new Uint8Array(msg.rom));
        } else if (emulator.has_default_rom()) {
            emulator.load_default_rom();
        } else {
            throw new Error(`No ROM provided and no embedded default for chip ${chip}`);
        }
        if (msg.efuse) {
            emulator.load_efuse(new Uint8Array(msg.efuse));
        }
        // In before the firmware loads, as the CLI's --sd. A card the
        // emulator refuses is reported, and the firmware loads without it.
        let sdCard = false;
        if (msg.sd) {
            try {
                emulator.sd_attach(new Uint8Array(msg.sd.image), msg.sd.options);
                sdCard = true;
            } catch (err) {
                postMessage({ type: 'error', message: `SD card not put in: ${err}` });
            }
        }
        emulator.set_boot_from_rom(!msg.skipRom);
        const data = new Uint8Array(msg.firmware);
        emulator.load_firmware(data);
        emulator.net_enable(true);
        postMessage({ type: 'loaded', chip, sdCard, ...machineInfo() });
        sendSnapshot(true);
    } catch (err) {
        postMessage({ type: 'error', message: `Load failed: ${err}` });
    }
}

// --- Networking ---

// Why the relay URL cannot work, or null
function relayUrlError(url) {
    try {
        const u = new URL(url);
        if (!['ws:', 'wss:', 'http:', 'https:'].includes(u.protocol)) return 'it must start with ws://, wss://, http:// or https://';
        return u.hostname ? null : 'it has no host';
    } catch {
        return 'it is not a valid URL';
    }
}

function setRelay(url) {
    const bad = url && relayUrlError(url);
    if (bad) {
        postMessage({ type: 'error', message: `Relay URL ${url}: ${bad}` });
        postMessage({ type: 'relay_failed' });
        return;
    }
    relayUrl = url;
    lastRelayState = '';
    if (!emulator) return;
    try {
        emulator.net_set_relay(url);
        // The worker drains no NAT events, so the NAT goes off with the relay
        if (!url) emulator.net_enable(false);
    } catch (e) {
        relayUrl = '';
        postMessage({ type: 'error', message: `Relay: ${e}` });
        postMessage({ type: 'relay_failed' });
    }
    postRelayState();
}

// Posts the relay state when it changed
function postRelayState() {
    if (!emulator || !relayUrl) return;
    const state = emulator.net_relay_state();
    const key = JSON.stringify(state);
    if (key === lastRelayState) return;
    lastRelayState = key;
    postMessage({ type: 'relay_state', state });
}

// Handle messages from main thread
onmessage = function(e) {
    const msg = e.data;

    switch (msg.type) {
        case 'init':
            initWasm(msg.wasmUrl);
            break;

        case 'load':
            if (!wasm) {
                pendingLoad = msg;
                postMessage({ type: 'error', message: 'WASM still loading, please wait...' });
            } else {
                handleLoad(msg);
            }
            break;

        case 'start':
            running = true;
            runLoop();
            break;

        case 'http_get':
            if (!running || !emulator) break;
            if (httpFlow !== null) emulator.net_tcp_close(httpFlow, true);
            httpRequestId = msg.id;
            try {
                httpFlow = emulator.net_tcp_connect(80);
                emulator.net_tcp_opened(httpFlow, true);
                emulator.net_tcp_send(httpFlow, new TextEncoder().encode(
                    'GET / HTTP/1.0\r\nHost: esp32\r\nConnection: close\r\n\r\n'));
            } catch {
                httpFlow = null;
                postMessage({type: 'http_end', id: httpRequestId});
            }
            break;

        case 'stop':
            running = false;
            sendSnapshot(true);
            break;

        case 'step': {
            if (!emulator) break;
            let output = emulator.run_batch(1);
            if (emulator.needs_restart()) {
                if (output) postMessage({ type: 'uart_output', data: output });
                output = '';
                try {
                    emulator.restart();
                    postMessage({ type: 'restarted' });
                } catch (err) {
                    postMessage({ type: 'error', message: `Restart failed: ${err}` });
                }
            }
            postMessage({
                type: 'step',
                output: output,
                pc: emulator.pc(),
                cycles: emulator.cycles(),
            });
            if (emulator.faulted()) {
                postMessage({ type: 'fault', report: emulator.fault_report() });
            }
            sendSnapshot(true);
            break;
        }

        case 'reset': {
            running = false;
            if (emulator) {
                try {
                    emulator.restart();
                    postMessage({ type: 'reset', reloaded: true, ...machineInfo() });
                    sendSnapshot(true);
                } catch (err) {
                    postMessage({ type: 'error', message: `Reset failed: ${err}` });
                    postMessage({ type: 'reset', reloaded: false });
                }
            } else {
                postMessage({ type: 'reset', reloaded: false });
            }
            break;
        }

        case 'uart_input':
            if (emulator) {
                emulator.uart_input(new Uint8Array(msg.data));
            }
            break;

        case 'gpio_input':
            if (emulator) {
                emulator.gpio_set_input(msg.pin, !!msg.high);
                sendSnapshot(true);
            }
            break;

        case 'read_mem':
            if (emulator) {
                postMessage({
                    type: 'mem',
                    addr: msg.addr >>> 0,
                    bytes: emulator.read_memory(msg.addr >>> 0, msg.len),
                });
            }
            break;

        case 'mem_watch':
            memWatch = msg.addr == null ? null : { addr: msg.addr >>> 0, len: msg.len };
            if (memWatch && emulator) sendSnapshot(true);
            break;

        case 'sd_save': {
            const image = emulator && emulator.sd_image();
            if (image) postMessage({ type: 'sd_image', data: image.buffer }, [image.buffer]);
            else postMessage({ type: 'error', message: 'No SD card is in' });
            break;
        }

        case 'relay_set':
            setRelay(msg.url);
            break;

        case 'set_batch_size':
            batchSize = msg.size;
            break;
    }
};

function runLoop() {
    if (!running || !emulator) return;

    const startTime = performance.now();
    let totalCycles = 0;
    let allOutput = '';
    // Wait before the next batch for the drift the emulator reports; the
    // worker cannot block, so setTimeout sleeps. Capped with the network up
    // so queued frames are not left waiting.
    let nextDelay = 0;

    // Run multiple batches per animation frame for throughput
    while (running) {
        const output = emulator.run_batch(batchSize);
        sendEmulatorProfile(output);
        allOutput += output;
        totalCycles += batchSize;

        // Handle software restart (esp_restart / OTA reboot)
        if (emulator.needs_restart()) {
            // Flush output before restart
            if (allOutput.length > 0) {
                postMessage({ type: 'uart_output', data: allOutput });
                allOutput = '';
            }
            try {
                for (const id of dataFlows.keys()) closeDataFlow(id);
                emulator.restart();
                profilePending = bridgeDashboard;
                uartTail = '';
                postMessage({ type: 'uart_output', data: '\r\n' });
                postMessage({ type: 'restarted', ...machineInfo() });
            } catch (err) {
                postMessage({ type: 'error', message: `Restart failed: ${err}` });
                running = false;
            }
            break;
        }

        // A CPU fault or intercepted panic: nothing runs until a reset
        if (emulator.faulted()) {
            if (allOutput.length > 0) {
                postMessage({ type: 'uart_output', data: allOutput });
                allOutput = '';
            }
            postMessage({ type: 'fault', report: emulator.fault_report() });
            running = false;
            break;
        }

        // With the relay off, no one takes the firmware's frames
        if (!relayUrl) drainBrowserNetwork();

        const drift = emulator.throttle_delay_ms(performance.now());
        if (drift > 0) {
            nextDelay = relayUrl ? Math.min(drift, 5) : drift;
            break;
        }

        // Yield every ~16ms for responsiveness
        if (performance.now() - startTime > 12) break;
    }

    if (allOutput.length > 0) {
        postMessage({ type: 'uart_output', data: allOutput });
    }

    // Send status update. A batch that ran for less than a millisecond has
    // no meaningful rate; report it as 0 rather than a huge or infinite one.
    const elapsedMs = performance.now() - startTime;
    postMessage({
        type: 'status',
        pc: emulator.pc(),
        cycles: emulator.cycles(),
        mips: elapsedMs >= 1 ? (totalCycles / elapsedMs / 1000).toFixed(1) : '0.0',
        now: performance.now(),
    });
    sendSnapshot(false);
    postRelayState();

    if (running) {
        if (nextDelay > 0) setTimeout(runLoop, nextDelay);
        else nextSlice.port2.postMessage(null);
    }
}

// Registers, per-hart PCs, GPIO pads and the watched memory window, rate
// limited while running; `force` sends one regardless (step, pause, load).
function sendSnapshot(force) {
    if (!emulator) return;
    const now = performance.now();
    if (!force && now - lastSnapshot < SNAPSHOT_INTERVAL_MS) return;
    lastSnapshot = now;

    const harts = emulator.num_harts();
    const pcs = [];
    for (let h = 0; h < harts; h++) pcs.push(emulator.hart_pc(h));

    const snap = {
        type: 'snapshot',
        regs: Array.from(emulator.registers()),
        pcs,
        gpio: Array.from(emulator.gpio_state()),
        cycles: emulator.cycles(),
    };
    if (memWatch) {
        snap.mem = { addr: memWatch.addr, bytes: emulator.read_memory(memWatch.addr, memWatch.len) };
    }
    postMessage(snap);
}
