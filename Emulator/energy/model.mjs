export const FIRST_DATE = '2025-10-01';
export const QUARTER = 15 * 60 * 1000;
const DAY = 24 * 60 * 60 * 1000;
const CAPACITY = 20;
const MIN_CHARGE = CAPACITY * 0.05;
const START_CHARGE = CAPACITY * 0.50;
const MAX_CHARGE_PER_QUARTER = 6 * QUARTER / 3_600_000;
const MAX_DISCHARGE_PER_QUARTER = 3 * QUARTER / 3_600_000;
const QUARTER_MINUTES = QUARTER / 60_000;
export const DEFAULT_BATTERY_PROFILES = {
    winter: { night: [60, 300], nightTarget: 100, day: [780, 900], dayEnergy: 2,
        morning: [450, 600], evening: [930, 1170], dischargePower: 3 },
    summer: { night: [120, 300], nightTarget: 50, day: [660, 960],
        morning: [450, 600], evening: [930, 1170], dischargePower: 3 },
};
const MAX_SOLAR_PER_QUARTER = 10 * QUARTER / 3_600_000;
const SOLAR_DAILY_MEAN_BY_MONTH = [4, 10, 20, 30, 45, 45, 45, 38, 30, 15, 5, 2];
const stockholm = { timeZone: 'Europe/Stockholm' };
const calendarFormat = new Intl.DateTimeFormat('sv-SE', stockholm);
const clockFormat = new Intl.DateTimeFormat('en-GB', {
    ...stockholm, hour: '2-digit', minute: '2-digit', hourCycle: 'h23',
});

export function localDate(time = Date.now()) {
    return calendarFormat.format(time);
}

export function batteryChargeFraction(energy) {
    return energy / CAPACITY;
}

export function shiftDate(date, days) {
    return new Date(Date.parse(date) + days * DAY).toISOString().slice(0, 10);
}

function localMidnight(date) {
    const utc = Date.parse(date);
    const [hour, minute] = clockFormat.format(utc).split(':').map(Number);
    return utc - (hour * 60 + minute) * 60 * 1000;
}

export function quarterTimes(date) {
    const start = localMidnight(date);
    const end = localMidnight(shiftDate(date, 1));
    const times = [];
    for (let time = start; time < end; time += QUARTER) {
        const clock = clockFormat.format(time);
        const [hour, minute] = clock.split(':').map(Number);
        const minutes = hour * 60 + minute;
        const offset = (Date.parse(date) + minutes * 60 * 1000 - time) / (60 * 60 * 1000);
        const label = end - start > DAY && hour === 2 ? `${clock} (UTC+${offset})` : clock;
        times.push({ time, minutes, label });
    }
    return times;
}

function random(value) {
    const hash = Math.sin(value * 127.1 + 311.7) * 43758.5453;
    return hash - Math.floor(hash);
}

function peak(hour, center, width) {
    return Math.exp(-(((hour - center) / width) ** 2));
}

function monthlySolarProfile(month) {
    const first = new Date(`${month}-01T00:00:00Z`);
    const monthIndex = first.getUTCMonth();
    const next = Date.UTC(first.getUTCFullYear(), monthIndex + 1, 1);
    const dayCount = (next - first.getTime()) / DAY;
    const seed = first.getTime() / DAY;
    const factors = Array.from({ length: dayCount }, (_, day) => 0.55 + 0.9 * random(seed + day + 2));
    const total = factors.reduce((sum, factor) => sum + factor, 0);
    return factors.map(factor => SOLAR_DAILY_MEAN_BY_MONTH[monthIndex] * dayCount * factor / total);
}

function distributeSolar(weights, dailyEnergy) {
    let remainingWeight = weights.reduce((sum, weight) => sum + weight, 0);
    let remainingEnergy = dailyEnergy;
    if (Math.max(...weights) * remainingEnergy / remainingWeight > MAX_SOLAR_PER_QUARTER) {
        // Spread energy above the peak limit over the other sunlit quarters.
        const sunlit = weights.filter(weight => weight > 0).sort((a, b) => b - a);
        if (dailyEnergy >= sunlit.length * MAX_SOLAR_PER_QUARTER) {
            return weights.map(weight => weight > 0 ? MAX_SOLAR_PER_QUARTER : 0);
        }
        for (const weight of sunlit) {
            if (weight * remainingEnergy / remainingWeight <= MAX_SOLAR_PER_QUARTER) break;
            remainingWeight -= weight;
            remainingEnergy -= MAX_SOLAR_PER_QUARTER;
        }
    }
    return weights.map(weight => Math.min(MAX_SOLAR_PER_QUARTER, weight * remainingEnergy / remainingWeight));
}

function dailyProfile(date, times, solarTarget) {
    const seed = Date.parse(date) / DAY;
    const summer = (1 + Math.cos(2 * Math.PI * (seed - Date.UTC(2026, 5, 21) / DAY) / 365.2425)) / 2;
    const consumption = (13 + 13 * (1 - summer)) * (0.8 + 0.4 * random(seed));
    const halfWindow = 2.5 + 3.5 * summer;
    const solarWeights = [];
    const loadWeights = [];
    for (const { minutes, time } of times) {
        const hour = (minutes + 7.5) / 60;
        const solarAngle = (hour - 13) / halfWindow;
        solarWeights.push(Math.abs(solarAngle) < 1 ? Math.cos(solarAngle * Math.PI / 2) ** 2 : 0);
        loadWeights.push((0.55 + 0.45 * peak(hour, 8, 2) + 0.85 * peak(hour, 18.5, 3))
            * (0.9 + 0.2 * random(time / QUARTER)));
    }
    const solar = distributeSolar(solarWeights, solarTarget);
    const loadSum = loadWeights.reduce((sum, weight) => sum + weight, 0);
    return times.map((quarter, index) => ({
        ...quarter,
        solar: solar[index],
        load: consumption * loadWeights[index] / loadSum,
        simulatedPrice: 0.15 + 0.48 * (1 - summer) + 0.5 * peak(quarter.minutes / 60, 8, 1.8)
            + 0.7 * peak(quarter.minutes / 60, 18, 2.2) - 0.45 * summer * peak(quarter.minutes / 60, 13, 2.7)
            + 0.6 * (random(seed + 9) - 0.5) + 0.12 * (random(quarter.time / QUARTER + 7) - 0.5),
    }));
}

export function inWindow(minutes, [start, end]) {
    return start <= minutes && minutes < end;
}

export function validBatteryProfiles(profiles) {
    const between = (value, min, max) => Number.isFinite(value) && min <= value && value <= max;
    const validWindow = window => Array.isArray(window) && window.length === 2
        && window.every(time => between(time, 0, 1440 - QUARTER_MINUTES) && time % QUARTER_MINUTES === 0)
        && window[0] < window[1];
    return ['winter', 'summer'].every(season => {
        const profile = profiles?.[season];
        return profile && ['night', 'day', 'morning', 'evening'].every(key => validWindow(profile[key]))
            && between(profile.nightTarget, 5, 100) && between(profile.dischargePower, 0, 3)
            && (season === 'summer' ? profile.dayEnergy === undefined : between(profile.dayEnergy, 0, CAPACITY));
    });
}

export function scheduledBatteryEnergy(minutes, quarter, charge, nightQuartersRemaining, profile = DEFAULT_BATTERY_PROFILES.winter) {
    if (inWindow(minutes, profile.morning) || inWindow(minutes, profile.evening)) {
        return -profile.dischargePower * QUARTER / 3_600_000;
    }
    if (inWindow(minutes, profile.night)) {
        return Math.max(0, CAPACITY * profile.nightTarget / 100 - charge) / nightQuartersRemaining;
    }
    if (inWindow(minutes, profile.day)) {
        if (profile.dayEnergy === undefined) return Math.max(0, quarter.solar - quarter.load);
        return profile.dayEnergy * QUARTER_MINUTES / (profile.day[1] - profile.day[0]);
    }
    return 0;
}

// Positive requests charge the battery. Negative requests discharge it.
export function batteryStep(charge, requested) {
    const energy = Math.min(MAX_CHARGE_PER_QUARTER, Math.max(-MAX_DISCHARGE_PER_QUARTER, requested));
    const next = Math.min(CAPACITY, Math.max(MIN_CHARGE, charge + energy));
    return {
        charge: next,
        batteryIn: Math.max(0, charge - next),
        batteryOut: Math.max(0, next - charge),
    };
}

export function createMonths(first, last, schedule = scheduledBatteryEnergy, profiles = DEFAULT_BATTERY_PROFILES) {
    const months = [];
    let month;
    let solarByDay;
    let profile;
    let charge = START_CHARGE;
    for (let date = first; date <= last; date = shiftDate(date, 1)) {
        const key = date.slice(0, 7);
        if (month?.key !== key) {
            month = { key, days: [] };
            solarByDay = monthlySolarProfile(key);
            const monthNumber = Number(key.slice(5));
            profile = profiles[monthNumber >= 4 && monthNumber <= 10 ? 'summer' : 'winter'];
            months.push(month);
        }
        const times = quarterTimes(date);
        let nightQuartersRemaining = times.filter(({ minutes }) => inWindow(minutes, profile.night)).length;
        const quarters = [];
        for (const quarter of dailyProfile(date, times, solarByDay[Number(date.slice(8)) - 1])) {
            const battery = batteryStep(charge, schedule(quarter.minutes, quarter, charge, nightQuartersRemaining, profile));
            if (inWindow(quarter.minutes, profile.night)) nightQuartersRemaining -= 1;
            charge = battery.charge;
            const solarNet = quarter.load - quarter.solar;
            const net = solarNet - battery.batteryIn + battery.batteryOut;
            quarters.push({
                ...quarter, ...battery,
                solarNet,
                gridIn: Math.max(0, net),
                gridOut: Math.max(0, -net),
                gridInMeasuredCount: 0,
                gridOutMeasuredCount: 0,
            });
        }
        month.days.push({ date, quarters });
    }
    for (const entry of months) applyPrices(entry);
    return months;
}

const sumFields = [
    'count', 'marketCount', 'load', 'solar', 'batteryIn', 'batteryOut',
    'gridIn', 'gridOut', 'gridInMeasuredCount', 'gridOutMeasuredCount',
    'baseline', 'withBattery', 'savings', 'batterySavings', 'priceSum',
];

export function applyGridMeasurements(month, measurements) {
    for (const day of month.days) {
        for (const quarter of day.quarters) {
            const [gridIn, gridOut] = measurements[quarter.time] ?? [];
            const simulatedNet = quarter.solarNet - quarter.batteryIn + quarter.batteryOut;
            quarter.gridInMeasuredCount = Number.isFinite(gridIn) ? 1 : 0;
            quarter.gridOutMeasuredCount = Number.isFinite(gridOut) ? 1 : 0;
            quarter.gridIn = quarter.gridInMeasuredCount ? gridIn : Math.max(0, simulatedNet);
            quarter.gridOut = quarter.gridOutMeasuredCount ? gridOut : Math.max(0, -simulatedNet);
            // Use the same house consumption for the measured scenario and its price comparison.
            const load = quarter.gridIn - quarter.gridOut + quarter.solar
                + quarter.batteryIn - quarter.batteryOut;
            quarter.load = Math.abs(load) < 1e-9 ? 0 : load;
        }
    }
}

function aggregate(rows) {
    const result = Object.fromEntries(sumFields.map(key => [key, 0]));
    let minCharge = Infinity;
    let maxCharge = -Infinity;
    for (const row of rows) {
        for (const key of sumFields) result[key] += row[key];
        minCharge = Math.min(minCharge, row.minCharge ?? row.charge);
        maxCharge = Math.max(maxCharge, row.maxCharge ?? row.charge);
    }
    result.charge = rows.at(-1)?.charge;
    if (result.count) {
        result.minCharge = minCharge;
        result.maxCharge = maxCharge;
        result.price = result.priceSum / result.count;
    }
    return result;
}

export function applyPrices(month, prices = {}, imported = {}) {
    for (const day of month.days) {
        for (const quarter of day.quarters) {
            const marketPrice = prices[quarter.time] ?? imported[quarter.time];
            quarter.count = 1;
            quarter.marketCount = Number.isFinite(marketPrice) ? 1 : 0;
            quarter.price = quarter.marketCount ? marketPrice : quarter.simulatedPrice;
            quarter.priceSum = quarter.price;
            quarter.baseline = quarter.load * quarter.price;
            quarter.withBattery = (quarter.gridIn - quarter.gridOut) * quarter.price;
            quarter.savings = quarter.baseline - quarter.withBattery;
            // Both scenarios use the same modeled house, solar generation and spot price.
            quarter.batterySavings = (quarter.batteryIn - quarter.batteryOut) * quarter.price;
        }
        day.total = aggregate(day.quarters);
    }
    month.total = aggregate(month.days.map(day => day.total));
}

// Elbarometern exports interval timestamps with UTC offsets and prices in SEK/kWh.
export function readPriceCsv(text) {
    const [header, ...lines] = text.trim().split(/\r?\n/);
    const delimiter = header.includes(';') ? ';' : ',';
    const fields = line => line.split(delimiter).map(value => value.trim().replace(/^"(.*)"$/, '$1'));
    const names = fields(header).map(name => name.toLowerCase());
    const positions = ['time_start', 'time_end', 'sek_per_kwh_ex_vat'].map(name => names.indexOf(name));
    if (positions.includes(-1)) {
        throw new Error('Välj Elbarometerns SE3-fil i CSV-format, med priser exklusive moms.');
    }

    const timestamp = /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}(?::\d{2})?(?:Z|[+-]\d{2}:\d{2})$/;
    const prices = {};
    for (const line of lines) {
        if (!line.trim()) continue;
        const row = fields(line);
        const [start, end, value] = positions.map(index => row[index]);
        const time = Date.parse(start);
        const duration = Date.parse(end) - time;
        const price = Number(value?.replace(',', '.'));
        if (timestamp.test(start) && timestamp.test(end) && time % QUARTER === 0
                && duration === QUARTER && value && Number.isFinite(price)) {
            prices[time] = price;
        }
    }
    return prices;
}

export async function fetchPrices(from, to, { cached = false } = {}) {
    const query = new URLSearchParams({ from, to });
    if (cached) query.set('cached', '1');
    const response = await fetch(`/api/energy/prices?${query}`, { cache: 'no-store' });
    if (!response.ok) throw new Error('Prislistan är tillfälligt otillgänglig.');
    return (await response.json()).prices;
}

export async function storeImportedPrices(month, prices) {
    const query = new URLSearchParams({ month });
    const response = await fetch(`/api/energy/prices/import?${query}`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(prices),
    });
    if (!response.ok) throw new Error('Priserna kunde inte sparas i den lokala databasen.');
    return (await response.json()).prices;
}

export async function getUpcomingPrices(hours = 48, now = Date.now(), { test = false } = {}) {
    const start = Math.floor(now / QUARTER) * QUARTER;
    const end = start + hours * 60 * 60 * 1000;
    const response = await fetch(`/api/energy/prices/upcoming${test ? '/test' : ''}`, {
        cache: 'no-store', headers: { 'X-Emulator-Config': 'energy' },
    });
    if (!response.ok) throw new Error('Emulatorn kunde inte kontrollera framtida priser.');
    const { prices, days, checks, added } = await response.json();
    const stateByDay = new Map(days.map(({ date, state }) => [date, state]));
    const marketHorizon = days.at(-1)?.date;
    const quarters = [];
    for (let time = start; time < end; time += QUARTER) {
        const date = localDate(time);
        const state = stateByDay.get(date) ?? (date > marketHorizon ? 'not_published' : 'missing');
        quarters.push({ time, price: prices[time] ?? null, state });
    }
    return { quarters, days, checks, added };
}
