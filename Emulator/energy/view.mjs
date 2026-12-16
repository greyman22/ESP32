import { DEFAULT_BATTERY_PROFILES, FIRST_DATE, QUARTER, applyGridMeasurements, applyPrices, batteryChargeFraction, createMonths, fetchPrices, getUpcomingPrices, localDate, readPriceCsv, storeImportedPrices, validBatteryProfiles } from './model.mjs';
import { setupWeather } from './weather.mjs';
import { dailyConsumption, projectEnergy } from './projection.mjs';

const number = new Intl.NumberFormat('sv-SE', { minimumFractionDigits: 2, maximumFractionDigits: 2 });
const signedAmount = new Intl.NumberFormat('sv-SE', {
    minimumFractionDigits: 2, maximumFractionDigits: 2, signDisplay: 'exceptZero',
});
const integer = new Intl.NumberFormat('sv-SE', { maximumFractionDigits: 0 });
const percent = new Intl.NumberFormat('sv-SE', { style: 'percent', maximumFractionDigits: 2 });
const weatherAmount = new Intl.NumberFormat('sv-SE', { maximumFractionDigits: 3 });
const monthName = new Intl.DateTimeFormat('sv-SE', { month: 'long', year: 'numeric', timeZone: 'UTC' });
const dayName = new Intl.DateTimeFormat('sv-SE', { weekday: 'short', day: 'numeric', month: 'short', timeZone: 'UTC' });
const columns = [
    ['load', 'Husets förbrukning', 'kWh'],
    ['baseline', 'Utan sol och batteri', 'kr'],
    ['withBattery', 'Med sol och batteri', 'kr'],
    ['savings', 'Vinst/förlust', 'kr'],
    ['batterySavings', 'Batteriets besparing', 'kr'],
    ['solar', 'Solproduktion', 'kWh'],
    ['gridIn', 'Köpt el', 'kWh'],
    ['gridOut', 'Såld el', 'kWh'],
    ['batteryIn', 'Från batteriet', 'kWh'],
    ['batteryOut', 'Till batteriet', 'kWh'],
    ['charge', 'Laddnivå', '%'],
    ['price', 'Spotpris', 'kr/kWh'],
    ['marketCount', 'Kvartar med marknadspris', 'andel'],
    ['weatherTemp', 'Utetemperatur', '°C'],
    ['weatherSun', 'Solinstrålning', 'kWh/m²'],
];

const head = document.querySelector('#head');
const rows = document.querySelector('#rows');
const showAll = document.querySelector('#show-all');
const projectionHead = document.querySelector('#projection-head');
const projectionRows = document.querySelector('#projection-rows');
const projectionStatus = document.querySelector('#projection-status');
const projectionInfo = document.querySelector('#projection-info');
const projectionTemperature = document.querySelector('#projection-temperature');
const projectionExample = document.querySelector('#projection-example');
const expandedProjectionDays = new Set();
let projectionWeather = {};
const profileButton = document.querySelector('#open-profiles');
const profileDialog = document.querySelector('#profiles-dialog');
const profileForm = document.querySelector('#profiles-form');
const profileFields = document.querySelector('#profile-fields');
const profileStatus = document.querySelector('#profiles-status');
const resetProfiles = document.querySelector('#reset-profiles');
const meterStatus = document.querySelector('#meter-status');
const historyIndicator = document.querySelector('#history-indicator');
const historyDialog = document.querySelector('#history-dialog');
const historyMonths = document.querySelector('#history-months');
const historyStatus = document.querySelector('#history-status');
const testPriceFetch = document.querySelector('#test-price-fetch');
const priceTestStatus = document.querySelector('#price-test-status');
const priceTestResults = document.querySelector('#price-test-results');
const futureIndicator = document.querySelector('#future-indicator');
const futureDialog = document.querySelector('#future-dialog');
const futureStatus = document.querySelector('#future-status');
const futureHours = document.querySelector('#future-hours');
const futureGraph = document.querySelector('#future-graph');
const futureRows = document.querySelector('#future-rows');
const refreshFuture = document.querySelector('#refresh-future');
const futureTestStatus = document.querySelector('#future-test-status');
const futureTestResults = document.querySelector('#future-test-results');
const storageKey = 'energy.se3.imported-quarter-prices.v1';
const profileStorageKey = 'energy.battery-profiles.v1';
let batteryProfiles = DEFAULT_BATTERY_PROFILES;
try {
    const saved = JSON.parse(localStorage.getItem(profileStorageKey));
    if (validBatteryProfiles(saved)) batteryProfiles = saved;
} catch {
    // Defaults are available when the browser cannot read saved profiles.
}
let today = localDate();
let months = createMonths(FIRST_DATE, today, undefined, batteryProfiles).reverse();
const expanded = [];
const monthUi = new Map();
let imported = {};
let historyReady = false;
let historyRunning = false;
let upcoming = [];
let upcomingDays = [];
let futureReady = false;
try {
    const saved = JSON.parse(localStorage.getItem(storageKey));
    if (saved && typeof saved === 'object' && !Array.isArray(saved)) imported = saved;
} catch {
    // The local database and the monthly CSV import are still available.
}
if (Object.keys(imported).length) {
    for (const month of months) applyPrices(month, {}, imported);
}

function visibleColumns() {
    return showAll.checked ? columns : columns.slice(0, 4);
}

function paintHeaders() {
    const row = document.createElement('tr');
    const period = document.createElement('th');
    period.scope = 'col';
    period.textContent = 'Period';
    row.append(period);
    for (const [, label, unit] of visibleColumns()) {
        const cell = document.createElement('th');
        const units = document.createElement('small');
        cell.scope = 'col';
        cell.textContent = label;
        if (label === 'Laddnivå') cell.title = 'Nivån vid kvartens slut. Dag och månad visar också periodens lägsta och högsta nivå.';
        if (label === 'Spotpris') cell.title = 'Kvartens spotpris. På dag- och månadsrader visas tidsmedelpriset av kvartarna i perioden.';
        units.textContent = unit;
        cell.append(units);
        row.append(cell);
    }
    head.replaceChildren(row);
}

function formattedValue(data, key, unit) {
    if (key === 'marketCount') return `${integer.format(data.marketCount)} / ${integer.format(data.count)}`;
    if (key === 'charge') {
        if (!Number.isFinite(data.charge)) return '-';
        const format = energy => percent.format(batteryChargeFraction(energy));
        const end = format(data.charge);
        return data.minCharge === undefined ? end
            : `${end} vid slut · ${format(data.minCharge)}–${format(data.maxCharge)}`;
    }
    if (data[key] === undefined) return '—';
    if (key === 'weatherTemp' || key === 'weatherSun') return `${weatherAmount.format(data[key])}\u00a0${unit}`;
    const format = key === 'savings' || key === 'batterySavings' ? signedAmount : number;
    const value = format.format(data[key]);
    return unit === 'kr' || unit === 'kr/kWh' ? `${value}\u00a0${unit}` : value;
}

const sourceIcons = {
    simulated: ['◇', 'Simulerat värde'],
    mixed: ['◐', 'Blandning av simulerade och uppmätta eller publicerade uppgifter'],
    recorded: ['●', 'Bygger på uppmätta eller publicerade uppgifter'],
};

function dataOrigin(recorded, total) {
    if (recorded === total) return 'recorded';
    return recorded ? 'mixed' : 'simulated';
}

function valueOrigin(data, key) {
    const { count, marketCount, gridInMeasuredCount, gridOutMeasuredCount } = data;
    const actualInputs = marketCount + gridInMeasuredCount + gridOutMeasuredCount;
    switch (key) {
        case 'marketCount': return 'recorded';
        case 'price': return dataOrigin(marketCount, count);
        case 'gridIn': return dataOrigin(gridInMeasuredCount, count);
        case 'gridOut': return dataOrigin(gridOutMeasuredCount, count);
        case 'load': return gridInMeasuredCount || gridOutMeasuredCount ? 'mixed' : 'simulated';
        case 'withBattery': return dataOrigin(actualInputs, 3 * count);
        case 'baseline':
        case 'savings': return actualInputs ? 'mixed' : 'simulated';
        default: return 'simulated';
    }
}

function sourceIcon(origin, accessible = true) {
    const icon = document.createElement('span');
    const [glyph, description] = sourceIcons[origin];
    icon.className = 'source-icon';
    icon.dataset.origin = origin;
    icon.textContent = glyph;
    if (accessible) {
        icon.setAttribute('role', 'img');
        icon.setAttribute('aria-label', description);
        icon.title = description;
    } else {
        icon.setAttribute('aria-hidden', 'true');
    }
    return icon;
}

function rowSources(data) {
    const sources = document.createElement('span');
    sources.className = 'row-sources';
    const gridOrigin = dataOrigin(data.gridInMeasuredCount + data.gridOutMeasuredCount, 2 * data.count);
    const markers = [
        ['Sim. sol', 'simulated'],
        ['Sim. batteri', 'simulated'],
        [data.marketCount ? 'Delvis sim. pris' : 'Sim. pris', valueOrigin(data, 'price')],
        [gridOrigin === 'mixed' ? 'Delvis sim. nät' : 'Sim. nät', gridOrigin],
    ];
    for (const [label, origin] of markers) {
        if (origin === 'recorded') continue;
        const marker = document.createElement('small');
        marker.className = 'row-source';
        marker.append(sourceIcon(origin, false), label);
        sources.append(marker);
    }
    return sources;
}

function addRow(fragment, level, id, label, data) {
    const row = document.createElement('tr');
    row.className = ['month', 'day', 'quarter'][level];
    const header = document.createElement('th');
    header.scope = 'row';
    const item = document.createElement(level < 2 ? 'button' : 'span');
    item.className = 'label';
    if (level < 2) {
        const open = expanded[level] === id;
        const arrow = document.createElement('span');
        arrow.textContent = open ? '▾' : '▸';
        arrow.setAttribute('aria-hidden', 'true');
        item.type = 'button';
        item.id = `period-${id}`;
        item.setAttribute('aria-expanded', open);
        item.append(arrow, label);
        item.addEventListener('click', () => {
            expanded.length = level;
            if (!open) expanded.push(id);
            paintRows();
        });
    } else {
        item.textContent = label;
    }
    header.append(item, rowSources(data));
    row.append(header);
    const values = showAll.checked ? { ...data, ...weather.get(level, id) } : data;
    for (const [key, , unit] of visibleColumns()) {
        const cell = document.createElement('td');
        cell.append(formattedValue(values, key, unit));
        if (values[key] !== undefined || key === 'marketCount') {
            if (key === 'weatherTemp' || key === 'weatherSun') {
                const coverage = values[`${key}Count`] ?? 1;
                const icon = sourceIcon(coverage < data.count ? 'mixed' : 'recorded');
                const detail = `Arkiverad vädermodell, ${coverage} av ${data.count} kvartar`;
                icon.title = detail;
                icon.setAttribute('aria-label', detail);
                cell.append(icon);
            } else {
                cell.append(sourceIcon(valueOrigin(data, key)));
            }
        }
        row.append(cell);
    }
    fragment.append(row);
}

function paintRows() {
    const focused = rows.contains(document.activeElement) ? document.activeElement.id : '';
    const fragment = document.createDocumentFragment();
    for (const month of months) {
        addRow(fragment, 0, month.key, monthName.format(Date.parse(`${month.key}-01`)), month.total);
        if (expanded[0] !== month.key) continue;
        for (const day of month.days.toReversed()) {
            addRow(fragment, 1, day.date, dayName.format(Date.parse(day.date)), day.total);
            if (expanded[1] !== day.date) continue;
            for (const quarter of day.quarters) {
                addRow(fragment, 2, quarter.time, quarter.label, quarter);
            }
        }
    }
    rows.replaceChildren(fragment);
    if (focused) document.getElementById(focused)?.focus({ preventScroll: true });
    paintProjection();
}

const profileWindows = [
    ['night', 'Nattladdning'], ['day', 'Dagsladdning'],
    ['morning', 'Urladdning på morgonen'], ['evening', 'Urladdning på eftermiddagen'],
];

function timeInputValue(minutes) {
    return [Math.floor(minutes / 60), minutes % 60].map(value => String(value).padStart(2, '0')).join(':');
}

function profileInput(name, label, value, options) {
    const wrapper = document.createElement('label');
    const input = document.createElement('input');
    Object.assign(input, { name, required: true, ...options });
    input.value = value;
    wrapper.append(`${label} `, input);
    return wrapper;
}

function paintProfileForm(profiles) {
    const fragment = document.createDocumentFragment();
    for (const [season, label] of [['winter', 'Vinterprofilen'], ['summer', 'Sommarprofilen']]) {
        const values = profiles[season];
        const fieldset = document.createElement('fieldset');
        const legend = document.createElement('legend');
        legend.textContent = label;
        fieldset.append(legend);
        for (const [key, name] of profileWindows) {
            const rule = document.createElement('div');
            rule.className = 'profile-rule';
            const caption = document.createElement('span');
            caption.textContent = name;
            const time = { type: 'time', step: '900' };
            const from = profileInput(`${season}-${key}-from`, 'Från', timeInputValue(values[key][0]), time);
            const to = profileInput(`${season}-${key}-to`, 'Till', timeInputValue(values[key][1]), time);
            from.lastElementChild.setAttribute('aria-label', `${label}, ${name} från`);
            to.lastElementChild.setAttribute('aria-label', `${label}, ${name} till`);
            rule.append(caption, from, to);
            fieldset.append(rule);
        }
        const limits = document.createElement('div');
        limits.className = 'profile-rule';
        limits.append(
            profileInput(`${season}-nightTarget`, 'Nattens laddmål (%)', values.nightTarget,
                { type: 'number', min: '5', max: '100', step: '1' }),
            profileInput(`${season}-dischargePower`, 'Urladdning (kW)', values.dischargePower,
                { type: 'number', min: '0', max: '3', step: '0.1' }),
        );
        if (season === 'winter') {
            limits.append(profileInput('winter-dayEnergy', 'Dagsladdning (kWh)', values.dayEnergy,
                { type: 'number', min: '0', max: '20', step: '0.1' }));
        }
        fieldset.append(limits);
        fragment.append(fieldset);
    }
    profileFields.replaceChildren(fragment);
}

function readProfileForm() {
    const field = name => profileForm.elements.namedItem(name).value;
    const minutes = value => {
        const [hour, minute] = value.split(':').map(Number);
        return 60 * hour + minute;
    };
    const profiles = {};
    for (const season of ['winter', 'summer']) {
        const rules = Object.fromEntries(profileWindows.map(([key]) => [
            key, [minutes(field(`${season}-${key}-from`)), minutes(field(`${season}-${key}-to`))],
        ]));
        rules.nightTarget = Number(field(`${season}-nightTarget`));
        rules.dischargePower = Number(field(`${season}-dischargePower`));
        if (season === 'winter') rules.dayEnergy = Number(field('winter-dayEnergy'));
        profiles[season] = rules;
    }
    return profiles;
}

function recalculateBattery() {
    const recalculated = new Map(createMonths(FIRST_DATE, today, undefined, batteryProfiles)
        .map(month => [month.key, month.days]));
    for (const month of months) {
        const prices = {};
        const measurements = {};
        for (const day of month.days) {
            for (const quarter of day.quarters) {
                if (quarter.marketCount) prices[quarter.time] = quarter.price;
                if (quarter.gridInMeasuredCount || quarter.gridOutMeasuredCount) {
                    measurements[quarter.time] = [
                        quarter.gridInMeasuredCount ? quarter.gridIn : null,
                        quarter.gridOutMeasuredCount ? quarter.gridOut : null,
                    ];
                }
            }
        }
        month.days = recalculated.get(month.key);
        applyGridMeasurements(month, measurements);
        applyPrices(month, prices, imported);
    }
    paintRows();
    paintHistory();
}

function saveBatteryProfiles(event) {
    event.preventDefault();
    const profiles = readProfileForm();
    if (!validBatteryProfiles(profiles)) {
        profileStatus.textContent = 'Kontrollera att passen har en sluttid efter starttiden och att tiderna anges i hela kvartar.';
        return;
    }
    batteryProfiles = profiles;
    recalculateBattery();
    try {
        localStorage.setItem(profileStorageKey, JSON.stringify(profiles));
        profileStatus.textContent = 'Reglerna har sparats och simuleringen har räknats om.';
    } catch {
        profileStatus.textContent = 'Simuleringen har räknats om. Webbläsaren kunde inte spara reglerna till nästa besök.';
    }
}

const missingCount = month => month.total.count - month.total.marketCount;
const monthLabel = month => monthName.format(Date.parse(`${month.key}-01`));

function indicator(button, state, label) {
    button.dataset.state = state;
    button.textContent = label;
}

async function testPriceSources() {
    testPriceFetch.disabled = true;
    priceTestStatus.hidden = false;
    priceTestStatus.textContent = 'Hämtar en månadsfil och en dygnsfil direkt från prisservrarna…';
    priceTestResults.hidden = true;
    try {
        const response = await fetch('/api/energy/prices/test', {
            cache: 'no-store', headers: { 'X-Emulator-Config': 'energy' },
        });
        if (!response.ok) throw new Error();
        const { checks } = await response.json();
        const results = checks.map(check => {
            const result = document.createElement('li');
            const label = `${check.source}, ${check.period}`;
            result.textContent = check.status === 'error'
                ? `${label} · ${check.detail}`
                : `${label} · ${integer.format(check.received)} av ${integer.format(check.expected)} kvartspriser ${check.status === 'complete' ? '· Komplett' : '· Ofullständig'}`;
            return result;
        });
        priceTestResults.replaceChildren(...results);
        priceTestResults.hidden = false;
        priceTestStatus.textContent = 'Testet läser direkt från prisservrarna. Sparade priser påverkas inte.';
    } catch {
        priceTestStatus.textContent = 'Emulatorns testanrop gick inte att köra.';
    } finally {
        testPriceFetch.disabled = false;
    }
}

function makeMonthList() {
    monthUi.clear();
    historyMonths.replaceChildren();
    for (const month of months) {
        const row = document.createElement('li');
        const name = document.createElement('strong');
        name.textContent = monthLabel(month);
        const status = document.createElement('span');
        status.className = 'month-status';
        const retry = document.createElement('button');
        retry.type = 'button';
        retry.textContent = 'Försök hämta igen';
        retry.addEventListener('click', () => updateMonth(month, { retry: true }));
        const upload = document.createElement('label');
        upload.textContent = 'Ladda upp CSV för månaden ';
        const file = document.createElement('input');
        file.type = 'file';
        file.accept = '.csv,text/csv';
        file.addEventListener('change', () => importMonth(month, file));
        const source = document.createElement('a');
        source.href = `https://elbarometern.se/data/se3/${month.key}.csv`;
        source.textContent = 'Hämta SE3-filen';
        upload.append(file);
        const message = document.createElement('small');
        message.setAttribute('role', 'status');
        row.append(name, status, retry, upload, source, message);
        historyMonths.append(row);
        monthUi.set(month.key, { status, retry, upload, source, message, allowUpload: false, busy: false });
    }
}

function paintHistory() {
    const incomplete = months.filter(month => missingCount(month));
    const label = incomplete.length ? 'Saknas historiska priser' : 'Historiska priser kompletta';
    indicator(historyIndicator, historyReady ? (incomplete.length ? 'missing' : 'ok') : 'pending',
        historyReady ? label : 'Kontrollerar historiska priser');
    historyStatus.textContent = !historyReady ? 'Kontrollerar den lokala prisdatabasen…'
        : incomplete.length ? `${integer.format(incomplete.length)} månader har saknade kvartspriser.`
        : 'Samtliga historiska kvartspriser finns lokalt.';
    for (const month of months) {
        const ui = monthUi.get(month.key);
        const missing = missingCount(month);
        ui.status.dataset.state = !historyReady || ui.busy ? 'pending' : missing ? 'missing' : 'ok';
        ui.status.textContent = !historyReady || ui.busy ? 'Kontrollerar…'
            : missing ? `${integer.format(missing)} kvartar saknas` : 'Komplett';
        ui.retry.hidden = !historyReady || !missing;
        ui.retry.disabled = ui.busy;
        ui.upload.hidden = !missing || !ui.allowUpload;
        ui.source.hidden = ui.upload.hidden;
    }
}

async function updateMonth(month, { cached = false, retry = false } = {}) {
    const ui = monthUi.get(month.key);
    if (ui.busy || (!cached && !missingCount(month))) return;
    ui.busy = true;
    if (retry) ui.message.textContent = '';
    paintHistory();
    try {
        const prices = await fetchPrices(month.days[0].date, month.days.at(-1).date, { cached });
        applyPrices(month, prices, imported);
        paintRows();
    } catch {
        if (retry) ui.message.textContent = 'Priserna gick inte att hämta.';
    } finally {
        ui.busy = false;
        if (retry) ui.allowUpload = Boolean(missingCount(month));
        paintHistory();
    }
}

async function importMonth(month, input) {
    const file = input.files[0];
    if (!file) return;
    const ui = monthUi.get(month.key);
    if (ui.busy) return;
    ui.busy = true;
    input.disabled = true;
    paintHistory();
    try {
        if (/(?:^|[_-])se[124](?=[_.-]|$)/i.test(file.name)) throw new Error('Välj en fil för elområde SE3.');
        const allPrices = readPriceCsv(await file.text());
        const prices = Object.fromEntries(Object.entries(allPrices).filter(([time]) => {
            const date = localDate(Number(time));
            return date.startsWith(month.key) && date <= month.days.at(-1).date;
        }));
        if (!Object.keys(prices).length) throw new Error('Filen innehåller inga kvartspriser för den valda månaden.');
        const saved = await storeImportedPrices(month.key, prices);
        applyPrices(month, saved, imported);
        ui.message.textContent = 'Priserna har sparats lokalt.';
        paintRows();
        paintHistory();
    } catch (error) {
        ui.message.textContent = error.message;
    } finally {
        ui.busy = false;
        input.value = '';
        input.disabled = false;
        paintHistory();
    }
}

async function migrateImports() {
    const grouped = new Map();
    for (const [time, price] of Object.entries(imported)) {
        if (!Number.isFinite(price) || !Number.isFinite(Number(time))) continue;
        const month = localDate(Number(time)).slice(0, 7);
        if (!monthUi.has(month)) continue;
        if (!grouped.has(month)) grouped.set(month, {});
        grouped.get(month)[time] = price;
    }
    if (!grouped.size) return;
    try {
        for (const [month, prices] of grouped) await storeImportedPrices(month, prices);
        imported = {};
        localStorage.removeItem(storageKey);
    } catch {
        // Keep the earlier browser copy until the database accepts it.
    }
}

async function loadMeterReadings() {
    try {
        const response = await fetch('/api/energy/meter', {
            cache: 'no-store', headers: { 'X-Emulator-Config': 'energy' },
        });
        if (!response.ok) throw new Error();
        const { measurements, errors } = await response.json();
        for (const month of months) {
            applyGridMeasurements(month, measurements);
            applyPrices(month, {}, imported);
        }
        const bought = months.reduce((total, month) => total + month.total.gridInMeasuredCount, 0);
        const sold = months.reduce((total, month) => total + month.total.gridOutMeasuredCount, 0);
        const coverage = bought || sold
            ? `Nät · Uppmätt köpt el i ${integer.format(bought)} kvartar och såld el i ${integer.format(sold)} kvartar.`
            : 'Nät · Simulerat. Inga nätmätvärden hittades.';
        meterStatus.textContent = [coverage, ...errors].join(' ');
        paintRows();
    } catch {
        meterStatus.textContent = 'Nät · Simulerat. Mätvärdena kunde inte läsas in.';
    }
}

async function loadHistory() {
    historyRunning = true;
    try {
        await Promise.all([loadMeterReadings(), migrateImports()]);
        await Promise.all(months.map(month => updateMonth(month, { cached: true })));
        historyReady = true;
        paintHistory();
        await loadFuture();
        if (months.length) await updateMonth(months[0], { cached: true });
        for (const month of months) await updateMonth(month);
    } finally {
        historyRunning = false;
    }
}

const futureTime = new Intl.DateTimeFormat('sv-SE', {
    timeZone: 'Europe/Stockholm', weekday: 'short', day: 'numeric', month: 'short',
    hour: '2-digit', minute: '2-digit', timeZoneName: 'shortOffset',
});

function paintProjection() {
    const projectionColumns = showAll.checked ? columns
        : ['price', 'weatherTemp', 'load', 'solar'].map(key => columns.find(([column]) => column === key));
    const heading = document.createElement('tr');
    for (const [, label, unit] of [['', 'Period', ''], ...projectionColumns]) {
        const cell = document.createElement('th');
        cell.scope = 'col';
        cell.textContent = label;
        if (unit) {
            const units = document.createElement('small');
            units.textContent = unit;
            cell.append(units);
        }
        heading.append(cell);
    }
    projectionHead.replaceChildren(heading);

    const focused = projectionRows.contains(document.activeElement) ? document.activeElement.id : '';
    const fragment = document.createDocumentFragment();
    const days = projectEnergy(Date.now(), projectionWeather, upcoming, months, batteryProfiles);
    function addProjectionRow(label, data, day) {
        const row = document.createElement('tr');
        row.className = day ? 'day' : 'quarter';
        const header = document.createElement('th');
        header.scope = 'row';
        if (day) {
            const button = document.createElement('button');
            const opened = expandedProjectionDays.has(day);
            button.id = `projection-${day}`;
            button.type = 'button';
            button.className = 'label';
            button.setAttribute('aria-expanded', opened);
            button.textContent = `${opened ? '▾' : '▸'} ${label}`;
            button.addEventListener('click', () => {
                if (opened) expandedProjectionDays.delete(day);
                else expandedProjectionDays.add(day);
                paintProjection();
            });
            header.append(button);
        } else {
            header.textContent = label;
        }
        row.append(header);
        for (const [key, , unit] of projectionColumns) {
            const cell = document.createElement('td');
            cell.textContent = formattedValue(data, key, unit);
            if (key === 'price' && Number.isFinite(data.price)) {
                const origin = dataOrigin(data.marketCount, data.count);
                const source = origin === 'recorded' ? 'Publicerat SE3-pris'
                    : origin === 'mixed' ? 'Publicerat SE3-pris och prisprognos' : 'Prisprognos från historiska SE3-priser';
                const marker = sourceIcon(origin, false);
                const label = document.createElement('small');
                label.textContent = origin === 'recorded' ? ' Publicerat' : origin === 'mixed' ? ' Delvis prognos' : ' Prognos';
                cell.title = source;
                cell.append(marker, label);
            }
            row.append(cell);
        }
        fragment.append(row);
    }
    for (const { date, totals, quarters } of days) {
        const hours = weatherAmount.format(quarters.length / 4);
        addProjectionRow(`${dayName.format(Date.parse(date))} · ${hours} h`, totals, date);
        if (expandedProjectionDays.has(date)) {
            for (const quarter of quarters) addProjectionRow(quarter.label, quarter);
        }
    }
    projectionRows.replaceChildren(fragment);
    if (focused) document.getElementById(focused)?.focus({ preventScroll: true });
    const quarters = days.flatMap(day => day.quarters);
    const priced = quarters.filter(({ price }) => Number.isFinite(price)).length;
    const published = quarters.reduce((total, quarter) => total + quarter.marketCount, 0);
    const withTemp = quarters.filter(({ weatherTemp }) => Number.isFinite(weatherTemp)).length;
    const status = [
        `Temperatur för ${withTemp} av ${quarters.length} kvartar. Spotpris för ${priced} av ${quarters.length} kvartar (${published} publicerade).`,
        projectionWeather.error,
        projectionWeather.stale && withTemp ? 'Senast hämtade väderprognos visas.' : '',
        quarters.some(({ snowUncertain }) => snowUncertain) ? 'Snöstatus saknas för delar av perioden. Solelen är då skattad för fria paneler.' : '',
    ];
    projectionStatus.textContent = status.filter(Boolean).join(' ');
}

function showConsumptionExample() {
    const { load, household, heating, cooling } = dailyConsumption(projectionTemperature.valueAsNumber);
    projectionExample.textContent = Number.isFinite(load)
        ? `${number.format(load)} kWh per dygn · Hushållsel ${number.format(household)} · Värme ${number.format(heating)} · Kyla ${number.format(cooling)} kWh`
        : 'Ange en temperatur för att beräkna dygnsenergin.';
}

function chartElement(name, attrs, value = '') {
    const element = document.createElementNS('http://www.w3.org/2000/svg', name);
    for (const [key, attr] of Object.entries(attrs)) element.setAttribute(key, attr);
    element.textContent = value;
    return element;
}

function paintFutureGraph(quarters) {
    const prices = quarters.map(quarter => quarter.price).filter(Number.isFinite);
    if (!prices.length) {
        futureGraph.replaceChildren(chartElement('text', { x: 320, y: 112, 'text-anchor': 'middle' }, 'Inga publicerade priser i perioden'));
        return;
    }
    const min = Math.min(0, ...prices);
    const max = Math.max(0, ...prices);
    const x = index => 70 + 546 * index / quarters.length;
    const y = price => 172 - 146 * (price - min) / (max - min || 1);
    const graph = [];
    for (const price of new Set([min, 0, max])) {
        graph.push(chartElement('line', { x1: 70, x2: 616, y1: y(price), y2: y(price), class: 'chart-grid' }));
        graph.push(chartElement('text', { x: 62, y: y(price) + 4, 'text-anchor': 'end' }, number.format(price)));
    }
    graph.push(chartElement('text', { x: 12, y: 16 }, 'kr/kWh'));
    const duration = quarters.length / 4;
    for (const hours of [0, duration / 2, duration]) {
        graph.push(chartElement('text', { x: x(hours * 4), y: 204, 'text-anchor': 'middle' }, `+${hours} h`));
    }
    let path = '';
    let previous = false;
    quarters.forEach(({ price }, index) => {
        if (Number.isFinite(price)) path += `${previous ? 'L' : 'M'}${x(index)} ${y(price)} H${x(index + 1)} `;
        previous = Number.isFinite(price);
    });
    graph.push(chartElement('path', { d: path, class: 'chart-prices' }));
    futureGraph.replaceChildren(...graph);
}

function paintFuture() {
    const hours = Number(futureHours.value);
    const range = upcoming.slice(0, hours * 4);
    const count = quarters => quarters.filter(({ price }) => Number.isFinite(price)).length;
    const complete = upcomingDays.length === 2 && upcomingDays.every(day => day.state !== 'missing');
    indicator(futureIndicator, futureReady ? (complete ? 'ok' : 'missing') : 'pending',
        !futureReady ? 'Kontrollerar framtida priser' : complete ? 'Publicerade priser klara' : 'Saknas framtida priser');
    if (futureReady) {
        futureStatus.textContent = upcoming.length
            ? `Publicerade kvartspriser · 24 timmar ${count(upcoming.slice(0, 96))}/96 · 48 timmar ${count(upcoming)}/192. Nya priser tillkommer när marknaden publicerar dem.`
            : 'Emulatorn kunde inte kontrollera framtida priser.';
        if (upcomingDays.some(day => day.state === 'not_published')) {
            futureStatus.textContent += ' Morgondagens priser inväntas.';
        }
    }
    paintFutureGraph(range);
    const fragment = document.createDocumentFragment();
    for (const { time, price, state } of range) {
        const row = document.createElement('tr');
        const date = document.createElement('th');
        date.scope = 'row';
        date.textContent = futureTime.format(time);
        const value = document.createElement('td');
        value.textContent = Number.isFinite(price) ? `${number.format(price)}\u00a0kr/kWh`
            : state === 'not_published' ? 'Ej publicerat' : 'Saknas';
        row.append(date, value);
        fragment.append(row);
    }
    futureRows.replaceChildren(fragment);
}

async function loadFuture(test = false) {
    if (refreshFuture.disabled) return;
    refreshFuture.disabled = true;
    if (test) {
        futureTestStatus.hidden = false;
        futureTestStatus.textContent = 'Testar prisservrarna direkt…';
        futureTestResults.hidden = true;
    }
    try {
        const data = await getUpcomingPrices(48, Date.now(), { test });
        upcoming = data.quarters;
        upcomingDays = data.days;
        if (test) {
            const results = data.checks.map(check => {
                const row = document.createElement('li');
                const count = check.status === 'received' ? `${integer.format(check.received)} kvartspriser` : '';
                row.textContent = [check.source, check.period, count, check.detail].filter(Boolean).join(' · ');
                return row;
            });
            futureTestResults.replaceChildren(...results);
            futureTestResults.hidden = false;
            const stored = data.days.reduce((total, day) => total + day.received, 0);
            futureTestStatus.textContent = `${integer.format(data.added)} nya kvartspriser sparades. Databasen innehåller nu ${integer.format(stored)} kvartspriser för idag och imorgon.`;
        }
    } catch {
        if (test) futureTestStatus.textContent = 'Emulatorns testanrop gick inte att köra.';
    } finally {
        futureReady = true;
        refreshFuture.disabled = false;
        paintFuture();
        paintProjection();
    }
}

const weather = setupWeather(() => months, () => {
    if (showAll.checked) paintRows();
}, forecast => {
    projectionWeather = forecast;
    paintProjection();
});
showAll.addEventListener('change', () => {
    paintHeaders();
    paintRows();
});
profileButton.addEventListener('click', () => {
    paintProfileForm(batteryProfiles);
    profileStatus.textContent = '';
    profileDialog.showModal();
});
document.querySelector('#open-projection-info').addEventListener('click', () => {
    showConsumptionExample();
    projectionInfo.showModal();
});
projectionTemperature.addEventListener('input', showConsumptionExample);
profileForm.addEventListener('submit', saveBatteryProfiles);
resetProfiles.addEventListener('click', () => {
    paintProfileForm(DEFAULT_BATTERY_PROFILES);
    profileStatus.textContent = 'Förvalda regler visas. Välj Spara och räkna om för att använda dem.';
});
refreshFuture.addEventListener('click', () => loadFuture(true));
futureHours.addEventListener('change', paintFuture);
historyIndicator.addEventListener('click', () => historyDialog.showModal());
testPriceFetch.addEventListener('click', testPriceSources);
futureIndicator.addEventListener('click', () => futureDialog.showModal());
makeMonthList();
paintHeaders();
paintRows();
paintHistory();
paintFuture();
loadHistory();
weather.refresh();
setInterval(async () => {
    const date = localDate();
    if (date !== today && !historyRunning && !refreshFuture.disabled
            && !Array.from(monthUi.values()).some(ui => ui.busy)) {
        today = date;
        months = createMonths(FIRST_DATE, today, undefined, batteryProfiles).reverse();
        historyReady = false;
        makeMonthList();
        paintRows();
        paintHistory();
        weather.refresh();
        await loadHistory();
        return;
    }
    weather.refresh();
    await loadFuture();
    if (months.length) await updateMonth(months[0], { cached: true });
}, QUARTER);
