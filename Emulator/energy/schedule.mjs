import { BLOCK_LIMITS, DAYS, buildProfiles, novemberInputs, novemberOverviewSavings, priceBreakdown, profitAtFivePercent,
    scheduleRowLabel, simulateSchedule, suggestSchedule, timeLabel, validateSchedule } from './schedule-model.mjs';
import { DEFAULT_BATTERY_PROFILES, validBatteryProfiles } from './model.mjs';

const storage = 'energy.battery-schedules.v1';
const picker = document.querySelector('#schedule-picker');
const title = document.querySelector('#schedule-title');
const dataStatus = document.querySelector('#schedule-data');
const content = document.querySelector('#schedule-content');
const totals = document.querySelector('#schedule-totals');
const chart = document.querySelector('#schedule-chart');
const status = document.querySelector('#schedule-status');
const table = document.querySelector('#schedule-rows');
const reset = document.querySelector('#reset-schedule');
const priceDialog = document.querySelector('#schedule-price-dialog');
const priceTitle = document.querySelector('#schedule-price-title');
const priceSummary = document.querySelector('#schedule-price-summary');
const priceQuarters = document.querySelector('#schedule-price-quarters');
const priceQuarterDetails = document.querySelector('#schedule-price-quarter-details');
const priceDays = document.querySelector('#schedule-price-days');
const openNovember = document.querySelector('#open-november-scenario');
const novemberDialog = document.querySelector('#november-scenario');
const novemberStatus = document.querySelector('#november-status');
const novemberTotals = document.querySelector('#november-totals');
const novemberDays = document.querySelector('#november-days');
const novemberDetail = document.querySelector('#november-detail');
const novemberDetailTitle = document.querySelector('#november-detail-title');
const novemberDetailSummary = document.querySelector('#november-detail-summary');
const novemberChart = document.querySelector('#november-chart');
const novemberBlocks = document.querySelector('#november-blocks');
const novemberQuarters = document.querySelector('#november-quarters');
const novemberQuarterDetails = document.querySelector('#november-quarter-details');
const labels = new Map();
const modeButtons = new Map();
const suggestions = new Map();
const edits = new Map();
const savedEdits = new Map();
const optimizedNovember = new Map();
const format = new Intl.NumberFormat('sv-SE', { minimumFractionDigits: 2, maximumFractionDigits: 2 });
const precise = new Intl.NumberFormat('sv-SE', { minimumFractionDigits: 2, maximumFractionDigits: 5 });
const percent = new Intl.NumberFormat('sv-SE', { maximumFractionDigits: 2 });
const formatted = (value, unit) => `${format.format(value)} ${unit}`;
let selected = DAYS[0].id;
let blockLimit = BLOCK_LIMITS[0];
let profiles;
let history;
let runningNovember = false;
let metricCells = [];
let saveError = '';

function node(tag, value) {
    const element = document.createElement(tag);
    if (value !== undefined) element.textContent = value;
    return element;
}

for (let index = 0; index < DAYS.length; index += 2) {
    const field = node('fieldset');
    field.className = 'schedule-season';
    field.append(node('legend', DAYS[index].label));
    for (const day of DAYS.slice(index, index + 2)) {
        const label = day.weekend ? 'Lör–sön' : 'Mån–fre';
        const button = node('button', label);
        button.className = 'profile-button';
        button.type = 'button';
        button.setAttribute('aria-label', `${day.label}, ${label}`);
        button.setAttribute('aria-pressed', String(day.id === selected));
        button.addEventListener('click', () => showSchedule(day.id));
        labels.set(day.id, button);
        field.append(button);
    }
    picker.append(field);
}

const modeField = node('fieldset');
modeField.className = 'schedule-season';
modeField.append(node('legend', 'Schemapunkter'));
for (const blocks of BLOCK_LIMITS) {
    const button = node('button', `${blocks * 2} punkter`);
    button.className = 'profile-button';
    button.type = 'button';
    button.setAttribute('aria-label', `${blocks * 2} punkter, ${blocks} laddningar och ${blocks} urladdningar`);
    button.setAttribute('aria-pressed', String(blocks === blockLimit));
    button.addEventListener('click', () => {
        blockLimit = blocks;
        showSchedule(selected);
    });
    modeButtons.set(blocks, button);
    modeField.append(button);
}
picker.append(modeField);

function scheduleKey(id, blocks = blockLimit) {
    return blocks === BLOCK_LIMITS[0] ? id : `${id}:${blocks * 2}`;
}

function loadSaved() {
    try {
        const saved = JSON.parse(localStorage.getItem(storage));
        for (const day of DAYS) {
            for (const blocks of BLOCK_LIMITS) {
                const key = scheduleKey(day.id, blocks);
                const rows = saved?.[key];
                if (rows && !validateSchedule(rows, blocks)) {
                    savedEdits.set(key, rows);
                    edits.set(key, structuredClone(rows));
                }
            }
        }
    } catch {
        // Suggestions are still available if browser storage cannot be read.
    }
}

function persist() {
    try {
        localStorage.setItem(storage, JSON.stringify(Object.fromEntries(savedEdits)));
        saveError = '';
    } catch {
        saveError = 'Det gick inte att spara schemat i webbläsaren.';
    }
}

function suggested(profile, blocks = blockLimit) {
    const key = scheduleKey(profile.id, blocks);
    if (!suggestions.has(key)) suggestions.set(key, suggestSchedule(profile, blocks));
    return suggestions.get(key);
}

function currentRows(profile) {
    return edits.get(scheduleKey(profile.id)) ?? suggested(profile);
}

function showSchedule(id) {
    selected = id;
    for (const [key, button] of labels) button.setAttribute('aria-pressed', String(key === id));
    for (const [blocks, button] of modeButtons) button.setAttribute('aria-pressed', String(blocks === blockLimit));
    const day = DAYS.find(day => day.id === id);
    title.textContent = `${day.label} · ${day.weekend ? 'Lördag–söndag' : 'Måndag–fredag'}`;
    if (!profiles) return;
    const profile = profiles.get(id);
    reset.disabled = !edits.has(scheduleKey(id));
    content.hidden = !profile.count;
    if (!profile.count) {
        dataStatus.textContent = `Inga kompletta prisdygn för ${day.months} och vald dagtyp.`;
        return;
    }
    const weather = day.season === 'winter' ? '' : ` Väder för ${profile.weatherCount} av dessa dygn.`;
    dataStatus.textContent = `${day.months} · ${profile.count} prisdygn ${profile.first}–${profile.last}.${weather}`;
    renderInputs(profile);
    updateResults(profile);
}

function edit(profile, index, field, value, restoreFocus = false) {
    const key = scheduleKey(profile.id);
    if (!edits.has(key)) edits.set(key, structuredClone(suggested(profile)));
    const rows = edits.get(key);
    rows[index][field] = value;
    if (!validateSchedule(rows)) {
        savedEdits.set(key, structuredClone(rows));
        persist();
    }
    reset.disabled = false;
    if (field === 'start') renderInputs(profile, restoreFocus ? index : undefined);
    updateResults(profile);
}

function renderInputs(profile, focusIndex) {
    metricCells = [];
    const fragment = document.createDocumentFragment();
    const rows = currentRows(profile);
    const startOf = index => rows[index].start === '' ? Infinity : rows[index].start;
    const order = Array.from(rows.keys()).sort((a, b) => startOf(a) - startOf(b) || a - b);
    let focus;
    for (const index of order) {
        const row = rows[index];
        const tr = node('tr');
        tr.dataset.action = row.type;
        const name = scheduleRowLabel(index, blockLimit);
        const heading = node('th', name);
        heading.scope = 'row';
        tr.append(heading);
        for (const [field, label, first, last] of [['start', 'från', 0, 95], ['end', 'till', 1, 96]]) {
            const cell = node('td');
            const select = node('select');
            select.setAttribute('aria-label', `${name}, ${label}`);
            select.append(new Option('—', ''));
            for (let slot = first; slot <= last; slot++) select.append(new Option(timeLabel(slot), slot));
            select.value = String(row[field]);
            select.addEventListener('change', () => edit(profile, index, field,
                select.value === '' ? '' : Number(select.value), select === document.activeElement));
            if (field === 'start' && index === focusIndex) focus = select;
            cell.append(select);
            tr.append(cell);
        }
        const source = node('td', row.type === 'discharge' ? '—' : '');
        if (row.type === 'charge') {
            const select = node('select');
            select.setAttribute('aria-label', `${name}, laddkälla`);
            select.append(new Option('Nät och sol', 'grid'), new Option('Bara solöverskott', 'solar'));
            select.value = row.source;
            select.addEventListener('change', () => edit(profile, index, 'source', select.value));
            source.append(select);
        }
        const target = node('td');
        const input = node('input');
        input.type = 'number';
        input.min = '5';
        input.max = '100';
        input.step = 'any';
        input.value = Number.isFinite(row.target) ? String(row.target) : '';
        input.setAttribute('aria-label', `${name}, nivågräns i procent`);
        input.addEventListener('change', () => edit(profile, index, 'target', input.valueAsNumber));
        target.append(input, ' %');
        const metrics = [node('td'), node('td'), node('td')];
        metricCells[index] = metrics;
        tr.append(source, target, ...metrics);
        fragment.append(tr);
    }
    table.replaceChildren(fragment);
    focus?.focus({ preventScroll: true });
}

function svg(tag, attributes = {}, value = '') {
    const element = document.createElementNS('http://www.w3.org/2000/svg', tag);
    for (const [key, val] of Object.entries(attributes)) element.setAttribute(key, val);
    element.textContent = value;
    return element;
}

function drawChart(result, container = chart, comparison = null) {
    const titleId = `${container.id}-title`;
    const descriptionId = `${container.id}-description`;
    const graphic = svg('svg', { viewBox: '0 0 840 275', role: 'img', 'aria-labelledby': `${titleId} ${descriptionId}` });
    const x = slot => 55 + slot * 7.9;
    const y = level => 219 - (level - 5) * 1.8;
    graphic.append(svg('title', { id: titleId }, 'Batteriets laddnivå under dygnet'),
        svg('desc', { id: descriptionId }, `Börjar på 5 procent och slutar på ${percent.format(result.end)} procent. Grönt markerar laddning. Orange markerar urladdning.${comparison ? ' Streckad linje visar det fasta schemat.' : ''}`));
    for (const [slot, quarter] of result.quarters.entries()) {
        if (Math.abs(quarter.energy) < 1e-8) continue;
        graphic.append(svg('rect', { x: x(slot), y: 33, width: 7.91, height: 186,
            class: quarter.energy > 0 ? 'charge-band' : 'discharge-band' }));
    }
    for (const mark of [5, 25, 50, 75, 100]) {
        graphic.append(svg('line', { x1: x(0), x2: x(96), y1: y(mark), y2: y(mark),
            class: mark === 5 || mark === 100 ? 'limit-line' : 'grid-line' }),
        svg('text', { x: x(0) - 6, y: y(mark) + 4, 'text-anchor': 'end' }, `${mark} %`));
    }
    for (let slot = 0; slot <= 96; slot += 12) {
        graphic.append(svg('text', { x: x(slot), y: 240, 'text-anchor': 'middle' }, timeLabel(slot)));
    }
    const path = series => `M${x(0)} ${y(5)}${series.quarters.map((quarter, i) =>
        ` L${x(i + 1)} ${y(quarter.level)}`).join('')}`;
    graphic.append(svg('path', { d: path(result), class: 'level-line' }));
    if (comparison) {
        graphic.append(svg('path', { d: path(comparison), class: 'comparison-line' }),
            svg('line', { x1: 300, x2: 324, y1: 259, y2: 259, class: 'comparison-line' }),
            svg('text', { x: 331, y: 263 }, 'Fast höstschema'));
    }
    for (const [offset, color, label] of [[55, 'charge-band', 'Laddning'], [172, 'discharge-band', 'Urladdning']]) {
        graphic.append(svg('rect', { x: offset, y: 252, width: 16, height: 12, class: color }),
            svg('text', { x: offset + 23, y: 263 }, label));
    }
    container.replaceChildren(graphic);
}

function showPriceBreakdown(profile, { start, end }) {
    const breakdown = priceBreakdown(profile, start, end);
    const period = `${timeLabel(start)}–${timeLabel(end)}`;
    priceTitle.textContent = `Historiskt snitt kl. ${period}`;
    priceSummary.textContent = `${profile.label} · ${profile.weekend ? 'lördag–söndag' : 'måndag–fredag'} · ${format.format(breakdown.average)} kr/kWh från ${breakdown.count} kvartspriser (${breakdown.days.length} dygn × ${end - start} kvartar).`;
    priceQuarterDetails.open = false;
    priceQuarters.replaceChildren(...breakdown.quarters.map(({ slot, price }) => {
        const row = node('tr');
        const label = node('th', `${timeLabel(slot)}–${timeLabel(slot + 1)}`);
        label.scope = 'row';
        row.append(label, node('td', precise.format(price)));
        return row;
    }));

    const fragment = document.createDocumentFragment();
    for (const { date, values, average, min, max } of breakdown.days.toReversed()) {
        const row = node('tr');
        const day = node('th');
        day.scope = 'row';
        const toggle = node('button', date);
        toggle.type = 'button';
        toggle.className = 'price-details-button';
        toggle.setAttribute('aria-expanded', 'false');
        toggle.setAttribute('aria-label', `Visa kvartspriser för ${date}`);
        day.append(toggle);
        row.append(day, ...[average, min, max].map(value => node('td', precise.format(value))));

        const detail = node('tr');
        detail.hidden = true;
        const cell = node('td');
        cell.colSpan = 4;
        detail.append(cell);
        toggle.addEventListener('click', () => {
            detail.hidden = !detail.hidden;
            toggle.setAttribute('aria-expanded', String(!detail.hidden));
            if (!detail.hidden && !cell.firstChild) {
                const list = node('ul');
                list.className = 'price-evidence-values';
                list.append(...values.map((value, offset) =>
                    node('li', `${timeLabel(start + offset)} · ${precise.format(value)}`)));
                cell.append(list);
            }
        });
        fragment.append(row, detail);
    }
    priceDays.replaceChildren(fragment);
    priceDays.closest('.table-scroll').scrollTop = 0;
    priceDialog.showModal();
}

function updateResults(profile) {
    const rows = currentRows(profile);
    const error = validateSchedule(rows);
    const solar = !profile.weatherCount && profile.season !== 'winter' ? 'Väderhistorik saknas. Solel ingår inte i beräkningen.' : '';
    const result = error ? null : simulateSchedule(profile, rows);
    status.textContent = [error, solar, saveError, result && Math.abs(result.end - 5) > 1e-8
        ? `Batteriet slutar på ${percent.format(result.end)} %. Justera tiderna för att nå 5 %.` : ''].filter(Boolean).join(' ');
    for (const [index, cells] of metricCells.entries()) {
        const block = result?.blocks[index];
        if (block?.price == null) {
            cells.forEach(cell => { cell.textContent = '—'; });
            continue;
        }
        const button = node('button', format.format(block.price));
        button.type = 'button';
        button.className = 'price-details-button';
        button.setAttribute('aria-haspopup', 'dialog');
        button.setAttribute('aria-label', `${button.textContent} kr/kWh, visa underlag för ${timeLabel(block.start)}–${timeLabel(block.end)}`);
        button.addEventListener('click', () => showPriceBreakdown(profile, block));
        cells[0].replaceChildren(button);
        cells[1].textContent = format.format(block.energy);
        cells[2].textContent = format.format(block.value);
    }
    if (!result) {
        totals.replaceChildren();
        chart.replaceChildren();
        chart.hidden = true;
        return;
    }
    chart.hidden = false;
    const cards = [
        ['Estimerad dygnsvinst', formatted(result.profit, 'kr')],
        ['Laddkostnad', formatted(result.cost, 'kr')],
        ['Urladdningsvärde', formatted(result.value, 'kr')],
        ['Laddnivå vid dygnsslut', `${percent.format(result.end)} %`],
    ];
    if (profile.season === 'summer' && profile.weatherCount) {
        cards.push(['Såld el kl. 10–15', `${formatted(result.exportWithBattery, 'kWh')} (utan batteri ${formatted(result.exportBaseline, 'kWh')})`]);
    }
    showCards(totals, cards);
    drawChart(result);
}

function showCards(container, cards) {
    container.replaceChildren(...cards.map(([label, value]) => {
        const card = node('div');
        card.append(node('dt', label), node('dd', value));
        return card;
    }));
}

function overviewProfiles() {
    try {
        const saved = JSON.parse(localStorage.getItem('energy.battery-profiles.v1'));
        if (validBatteryProfiles(saved)) return saved;
    } catch {
        // Use the same defaults as the economic overview.
    }
    return DEFAULT_BATTERY_PROFILES;
}

function tableRow(values, heading) {
    const row = node('tr');
    const header = node('th');
    header.scope = 'row';
    header.append(heading);
    row.append(header, ...values.map(value => node('td', value)));
    return row;
}

function showNovemberDay({ date, optimized, fixed, fixedProfit }) {
    novemberDetail.hidden = false;
    novemberDetailTitle.textContent = date;
    novemberDetailSummary.textContent =
        `Planerat dagen före ${formatted(optimized.profit, 'kr')} · Fast höstschema ${formatted(fixedProfit, 'kr')} · Fast schema slutar på ${percent.format(fixed.end)} %.`;
    drawChart(optimized, novemberChart, fixed);
    const rows = [];
    for (const [label, result] of [['Planerat dagen före', optimized], ['Fast höstschema', fixed]]) {
        const blocks = result.blocks.filter(block => block.start !== '').sort((a, b) => a.start - b.start);
        for (const { type, source, start, end, energy, price, value } of blocks) {
            const action = type === 'discharge' ? 'Urladdning' : source === 'solar' ? 'Laddning från sol' : 'Laddning';
            rows.push(tableRow([action, `${timeLabel(start)}–${timeLabel(end)}`,
                format.format(energy), format.format(price), format.format(value)], label));
        }
    }
    novemberBlocks.replaceChildren(...rows);
    novemberQuarters.replaceChildren(...optimized.quarters.map(({ price, level }, slot) =>
        tableRow([precise.format(price), percent.format(level), percent.format(fixed.quarters[slot].level)], timeLabel(slot))));
    novemberQuarterDetails.open = false;
    novemberDetailTitle.focus();
}

async function runNovember() {
    if (runningNovember) return;
    runningNovember = true;
    novemberDetail.hidden = true;
    novemberTotals.replaceChildren();
    novemberDays.replaceChildren();
    novemberStatus.textContent = 'Läser novemberpriser…';
    try {
        const entries = novemberInputs(history);
        if (!entries.length) {
            novemberStatus.textContent = 'Det finns inga kompletta prisdygn för november 2026.';
            return;
        }

        const fixedSchedules = new Map();
        for (const id of new Set(entries.map(({ profile }) => profile.id))) {
            const key = scheduleKey(id, 8);
            fixedSchedules.set(id, savedEdits.get(key) ?? suggested(profiles.get(id), 8));
        }
        let optimizedTotal = 0;
        let fixedTotal = 0;
        let withSolarWindowTotal = 0;
        const rows = [];
        for (const [index, { date, profile }] of entries.entries()) {
            novemberStatus.textContent = `Räknar dygn ${index + 1} av ${entries.length}…`;
            await new Promise(resolve => setTimeout(resolve, 0));
            if (!optimizedNovember.has(date)) {
                const optimized = simulateSchedule(profile, suggestSchedule(profile, 8));
                const withSolarWindow = { ...profile, reserveSolar: profile.weatherCount > 0 };
                const solarWindowProfit = withSolarWindow.reserveSolar === profile.reserveSolar ? optimized.profit
                    : simulateSchedule(withSolarWindow, suggestSchedule(withSolarWindow, 8)).profit;
                optimizedNovember.set(date, { optimized, solarWindowProfit });
            }
            const { optimized, solarWindowProfit } = optimizedNovember.get(date);
            const fixed = simulateSchedule(profile, fixedSchedules.get(profile.id));
            const fixedProfit = profitAtFivePercent(profile, fixed);
            optimizedTotal += optimized.profit;
            fixedTotal += fixedProfit;
            withSolarWindowTotal += solarWindowProfit;
            const button = node('button', date);
            button.type = 'button';
            button.className = 'price-details-button';
            button.addEventListener('click', () => showNovemberDay({ date, optimized, fixed, fixedProfit }));
            rows.push(tableRow([optimized.profit, fixedProfit, optimized.profit - fixedProfit, solarWindowProfit]
                .map(value => formatted(value, 'kr')), button));
        }
        novemberDays.replaceChildren(...rows);
        showCards(novemberTotals, [
            ['Planerat dagen före', formatted(optimizedTotal, 'kr')],
            ['Fast höstschema · 16 punkter', formatted(fixedTotal, 'kr')],
            ['Skillnad mot fast höstschema', formatted(optimizedTotal - fixedTotal, 'kr')],
            ['Dagsplanerat med höstens solfönster', formatted(withSolarWindowTotal, 'kr')],
            ['Batteriets besparing i Ekonomisk översikt', formatted(novemberOverviewSavings(entries, overviewProfiles()), 'kr')],
        ]);
        novemberStatus.textContent = entries.length === 30 ? 'Alla 30 novemberdygn ingår.'
            : `${entries.length} av 30 dygn har kompletta prisuppgifter. Summorna gäller bara de dygnen.`;
        if (entries.some(({ profile }) => !profile.weatherCount)) novemberStatus.textContent += ' Solunderlag saknas för en eller flera dagtyper.';
    } catch {
        novemberStatus.textContent = 'Det gick inte att beräkna novembertestet.';
    } finally {
        runningNovember = false;
    }
}

openNovember.addEventListener('click', () => {
    novemberDialog.showModal();
    novemberDialog.scrollTop = 0;
    runNovember();
});

reset.addEventListener('click', () => {
    const key = scheduleKey(selected);
    edits.delete(key);
    savedEdits.delete(key);
    persist();
    showSchedule(selected);
});

async function loadHistory() {
    try {
        const response = await fetch('/api/energy/schedule-history', {
            cache: 'no-store', headers: { 'X-Emulator-Config': 'energy' },
        });
        if (!response.ok) throw new Error();
        history = (await response.json()).days;
        profiles = buildProfiles(history);
        showSchedule(selected);
        openNovember.disabled = false;
    } catch {
        dataStatus.textContent = 'Historiska data kunde inte läsas.';
    }
}

loadSaved();
loadHistory();
