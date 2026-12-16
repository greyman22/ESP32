import { dailyConsumption, solarForQuarter } from './projection.mjs';
import { FIRST_DATE, QUARTER, applyPrices, createMonths } from './model.mjs';

export const DAYS = [
    ['winter', 'Vinter', 'december–februari'],
    ['spring', 'Vår', 'mars–maj'],
    ['summer', 'Sommar', 'juni–augusti'],
    ['autumn', 'Höst', 'september–november'],
].flatMap(([season, label, months]) => [
    { id: `${season}-weekday`, season, label, months, weekend: false },
    { id: `${season}-weekend`, season, label, months, weekend: true },
]);

const CAPACITY = 20;
const FLOOR = 1;
const STEP = 0.05;
const LEVELS = Math.round((CAPACITY - FLOOR) / STEP) + 1;
const SLOTS = 96;
const CHARGE = 1.5;
const DISCHARGE = 0.75;
const CHARGE_STEPS = Math.round(CHARGE / STEP);
const DISCHARGE_STEPS = Math.round(DISCHARGE / STEP);
const IDLE = 0;
const GRID = 1;
const SOLAR = 2;
const USE = 3;
export const BLOCK_LIMITS = [4, 8];
export const NOVEMBER_SCENARIO = '2026-11';

const sum = values => values.reduce((total, value) => total + value, 0);
const mean = values => sum(values) / values.length;
const levelPercent = energy => energy / CAPACITY * 100;
const inSolarWindow = slot => slot >= 9 * 4 && slot < 16 * 4;
const protectSummer = (profile, slot) => profile.season === 'summer' && slot >= 10 * 4 && slot < 15 * 4;

export function timeLabel(slot) {
    return `${String(Math.floor(slot / 4)).padStart(2, '0')}:${String(slot % 4 * 15).padStart(2, '0')}`;
}

export function scheduleRowLabel(index, blocks = BLOCK_LIMITS[0]) {
    return `${index < blocks ? 'Laddning' : 'Urladdning'} ${index % blocks + 1}`;
}

export function buildProfiles(days) {
    const groups = new Map(DAYS.map(day => [day.id, []]));
    for (const [date, start, prices, weather] of days) {
        const month = Number(date.slice(5, 7));
        const season = DAYS[Math.floor(month % 12 / 3) * 2].season;
        const weekday = new Date(`${date}T00:00:00Z`).getUTCDay();
        groups.get(`${season}-${weekday === 0 || weekday === 6 ? 'weekend' : 'weekday'}`).push({ date, start, prices, weather });
    }

    return new Map(DAYS.map(day => {
        const records = groups.get(day.id);
        const weatherDays = records.filter(({ weather }) => weather.length === 24
            && weather.every(values => Number.isFinite(values[0]) && (day.season === 'winter' || Number.isFinite(values[1]))));
        const weatherQuarters = weatherDays.map(({ start, weather }) => Array.from({ length: SLOTS }, (_, slot) => {
            const [temp, radiation] = weather[Math.floor(slot / 4)];
            return { load: dailyConsumption(temp).load / 96,
                solar: day.season === 'winter' ? 0 : solarForQuarter(start + slot * QUARTER, radiation, false) };
        }));
        const slots = records.length ? Array.from({ length: SLOTS }, (_, slot) => ({
            price: mean(records.map(({ prices }) => prices[slot])),
            surplus: weatherDays.length
                ? mean(weatherQuarters.map(values => Math.max(0, values[slot].solar - values[slot].load))) : null,
        })) : [];
        return [day.id, { ...day, slots, priceDays: records.map(({ date, prices }) => ({ date, prices })),
            count: records.length, weatherCount: weatherDays.length,
            first: records[0]?.date, last: records.at(-1)?.date }];
    }));
}

export function priceBreakdown(profile, start, end) {
    const quarters = profile.slots.slice(start, end).map(({ price }, offset) => ({ slot: start + offset, price }));
    const days = profile.priceDays.map(({ date, prices }) => {
        const values = prices.slice(start, end);
        return { date, values, average: mean(values), min: Math.min(...values), max: Math.max(...values) };
    });
    return {
        quarters, days,
        average: mean(quarters.map(({ price }) => price)),
        count: days.length * quarters.length,
    };
}

export function novemberInputs(history) {
    const reference = buildProfiles(history.filter(([date]) => date.startsWith('2025-11-')));
    return history.filter(([date]) => date.startsWith(`${NOVEMBER_SCENARIO}-`)).map(([date, start, prices]) => {
        const weekday = new Date(`${date}T00:00:00Z`).getUTCDay();
        const id = weekday === 0 || weekday === 6 ? 'autumn-weekend' : 'autumn-weekday';
        const profile = reference.get(id);
        const slots = prices.map((price, slot) => ({ price, surplus: profile.slots[slot]?.surplus ?? null }));
        const reserveSolar = slots.some(slot => solarChargeSteps(slot) > 0);
        return { date, start, profile: { ...profile, slots, reserveSolar } };
    });
}

export function novemberOverviewSavings(entries, batteryProfiles) {
    const lastDate = `${NOVEMBER_SCENARIO}-30`;
    const month = createMonths(FIRST_DATE, lastDate, undefined, batteryProfiles).at(-1);
    const prices = Object.fromEntries(entries.flatMap(({ start, profile }) =>
        profile.slots.map(({ price }, slot) => [start + slot * QUARTER, price])));
    const dates = new Set(entries.map(({ date }) => date));
    applyPrices(month, prices);
    return sum(month.days.filter(day => dates.has(day.date)).map(day => day.total.batterySavings));
}

export function emptySchedule(blocks = BLOCK_LIMITS[0]) {
    return [
        ...Array.from({ length: blocks }, () => ({ type: 'charge', source: 'grid', start: '', end: '', target: 100 })),
        ...Array.from({ length: blocks }, () => ({ type: 'discharge', start: '', end: '', target: 5 })),
    ];
}

export function validateSchedule(rows, blocks = rows?.length / 2) {
    if (!Array.isArray(rows) || !BLOCK_LIMITS.includes(blocks) || rows.length !== blocks * 2) {
        return 'Schemat måste ha 8 eller 16 rader, hälften för varje åtgärd.';
    }
    const occupied = new Set();
    for (const [index, row] of rows.entries()) {
        const type = index < blocks ? 'charge' : 'discharge';
        if (!row || row.type !== type || (type === 'charge' && !['grid', 'solar'].includes(row.source))) {
            return `Kontrollera schemaraden ${scheduleRowLabel(index, blocks)}.`;
        }
        if (row.start === '' && row.end === '') continue;
        if (!Number.isInteger(row.start) || !Number.isInteger(row.end)
                || row.start < 0 || row.end > SLOTS || row.start >= row.end
                || !Number.isFinite(row.target) || row.target < 5 || row.target > 100) {
            return `${scheduleRowLabel(index, blocks)} behöver start före slut och en nivå mellan 5 och 100 %.`;
        }
        for (let slot = row.start; slot < row.end; slot++) {
            if (occupied.has(slot)) return `Tiderna överlappar vid ${timeLabel(slot)}.`;
            occupied.add(slot);
        }
    }
    return '';
}

function solarChargeSteps({ surplus }) {
    return Math.min(CHARGE_STEPS, Math.floor(((surplus ?? 0) + 1e-10) / STEP));
}

export function simulateSchedule(profile, rows) {
    if (validateSchedule(rows) || !profile.slots.length) return null;
    const blocks = rows.map(row => ({ ...row, energy: 0, value: 0,
        price: row.start === '' ? null : mean(profile.slots.slice(row.start, row.end).map(slot => slot.price)) }));
    let level = FLOOR;
    let exportBaseline = 0;
    let exportWithBattery = 0;
    const quarters = profile.slots.map((slot, index) => {
        const block = blocks.find(row => row.start !== '' && row.start <= index && index < row.end);
        let energy = 0;
        if (block) {
            const target = block.target / 100 * CAPACITY;
            if (block.type === 'charge') {
                const limit = block.source === 'solar' ? solarChargeSteps(slot) * STEP : CHARGE;
                energy = Math.min(limit, Math.max(0, target - level));
            } else {
                energy = -Math.min(DISCHARGE, Math.max(0, level - target));
            }
            block.energy += Math.abs(energy);
            block.value += Math.abs(energy) * slot.price;
            level += energy;
        }
        if (protectSummer(profile, index)) {
            exportBaseline += slot.surplus ?? 0;
            exportWithBattery += Math.max(0, (slot.surplus ?? 0) - energy);
        }
        return { ...slot, energy, level: levelPercent(level) };
    });
    const cost = sum(blocks.filter(row => row.type === 'charge').map(row => row.value));
    const value = sum(blocks.filter(row => row.type === 'discharge').map(row => row.value));
    const end = levelPercent(level);
    return { blocks, quarters, cost, value, end, profit: value - cost, exportBaseline, exportWithBattery };
}

export function profitAtFivePercent(profile, result) {
    const remaining = Math.max(0, result.end * CAPACITY / 100 - FLOOR);
    return result.profit + remaining * profile.slots.at(-1).price;
}

export function suggestSchedule(profile, blocks = BLOCK_LIMITS[0]) {
    const rows = emptySchedule(blocks);
    if (!profile.slots.length) return rows;
    const blockCounts = blocks + 1;
    const actionCount = 4;
    const chargeStride = actionCount * blockCounts;
    const levelStride = chargeStride * blockCounts;
    const size = LEVELS * levelStride;
    const reserveSolar = profile.reserveSolar ?? (profile.season !== 'winter' && profile.weatherCount > 0);
    let values = new Float64Array(size).fill(-Infinity);
    let exports = new Float64Array(size);
    values[0] = 0;
    const trace = [];

    for (const [slot, weather] of profile.slots.entries()) {
        const nextValues = new Float64Array(size).fill(-Infinity);
        const nextExports = new Float64Array(size).fill(Infinity);
        const previousStates = new Int32Array(size).fill(-1);
        const solarWindow = reserveSolar && inSolarWindow(slot);
        const chargeAction = solarWindow ? SOLAR : GRID;
        const protectedSlot = protectSummer(profile, slot) && profile.weatherCount > 0;
        const holdRoom = solarWindow && slot === 9 * 4 && profile.season !== 'summer';
        const available = solarWindow ? solarChargeSteps(weather) : CHARGE_STEPS;

        for (let from = 0; from < size; from++) {
            if (!Number.isFinite(values[from])) continue;
            const previous = from % actionCount;
            const discharges = Math.floor(from / actionCount) % blockCounts;
            const charges = Math.floor(from / chargeStride) % blockCounts;
            const level = Math.floor(from / levelStride);
            if (holdRoom && FLOOR + level * STEP > 15) continue;
            function save(action, change, nextCharges, nextDischarges) {
                if (nextCharges > blocks || nextDischarges > blocks) return;
                const to = (level + change) * levelStride + nextCharges * chargeStride + nextDischarges * actionCount + action;
                const energy = change * STEP;
                const value = values[from] - energy * weather.price;
                const exported = exports[from] + (protectedSlot ? Math.max(0, weather.surplus - energy) : 0);
                if (exported < nextExports[to] - 1e-9
                        || (Math.abs(exported - nextExports[to]) < 1e-9 && value > nextValues[to] + 1e-9)) {
                    nextValues[to] = value;
                    nextExports[to] = exported;
                    previousStates[to] = from;
                }
            }
            save(IDLE, 0, charges, discharges);
            const charge = Math.min(available, LEVELS - 1 - level);
            if (charge > 0) save(chargeAction, charge, charges + Number(previous !== chargeAction), discharges);
            const discharge = Math.min(DISCHARGE_STEPS, level);
            if (discharge > 0 && !solarWindow) save(USE, -discharge, charges, discharges + Number(previous !== USE));
        }
        trace.push(previousStates);
        values = nextValues;
        exports = nextExports;
    }

    let best = 0;
    for (let index = 1; index < levelStride; index++) {
        if (exports[index] < exports[best] - 1e-9
                || (Math.abs(exports[index] - exports[best]) < 1e-9 && values[index] > values[best] + 1e-9)) best = index;
    }
    const actions = Array(SLOTS);
    for (let slot = SLOTS - 1; slot >= 0; slot--) {
        actions[slot] = { action: best % actionCount, level: FLOOR + Math.floor(best / levelStride) * STEP };
        best = trace[slot][best];
    }
    let chargeIndex = 0;
    let dischargeIndex = blocks;
    for (let start = 0; start < SLOTS;) {
        const { action } = actions[start];
        let end = start + 1;
        while (end < SLOTS && actions[end].action === action) end++;
        if (action !== IDLE) {
            const index = action === USE ? dischargeIndex++ : chargeIndex++;
            Object.assign(rows[index], { start, end, target: levelPercent(actions[end - 1].level) });
            if (action === SOLAR) rows[index].source = 'solar';
        }
        start = end;
    }
    return rows;
}
