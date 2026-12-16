import { QUARTER, batteryStep, inWindow, localDate, quarterTimes, scheduledBatteryEnergy, shiftDate } from './model.mjs';

const HOURS_PER_QUARTER = QUARTER / 3_600_000;
const HOUSEHOLD_KW = 0.72;
const HEATING_BALANCE = 17;
const HEATING_KW_PER_DEGREE = 0.25;
const COOLING_BALANCE = 22;
const COOLING_KW_PER_DEGREE = 0.15;
const SOLAR_SCALE = 8.8;
const SOLAR_LIMIT_KW = 10;
const SHADE_BELOW = 9;
const CLEAR_ABOVE = 23;
const RAD = Math.PI / 180;
const LATITUDE = 59.52 * RAD;
const LONGITUDE = 17.96;

export function dailyConsumption(temperature) {
    if (!Number.isFinite(temperature)) return {};
    const household = HOUSEHOLD_KW * 24;
    const heating = HEATING_KW_PER_DEGREE * Math.max(0, HEATING_BALANCE - temperature) * 24;
    const cooling = COOLING_KW_PER_DEGREE * Math.max(0, temperature - COOLING_BALANCE) * 24;
    return { household, heating, cooling, load: household + heating + cooling };
}

function sunElevation(time) {
    // NOAA fractional-year approximation at the midpoint of the quarter, in UTC.
    const utc = new Date(time + QUARTER / 2);
    const year = utc.getUTCFullYear();
    const start = Date.UTC(year, 0, 1);
    const gamma = 2 * Math.PI * (utc - start - 43_200_000) / (Date.UTC(year + 1, 0, 1) - start);
    const equation = 229.18 * (0.000075 + 0.001868 * Math.cos(gamma) - 0.032077 * Math.sin(gamma)
        - 0.014615 * Math.cos(2 * gamma) - 0.040849 * Math.sin(2 * gamma));
    const declination = 0.006918 - 0.399912 * Math.cos(gamma) + 0.070257 * Math.sin(gamma)
        - 0.006758 * Math.cos(2 * gamma) + 0.000907 * Math.sin(2 * gamma)
        - 0.002697 * Math.cos(3 * gamma) + 0.00148 * Math.sin(3 * gamma);
    const utcMinutes = (utc.getTime() % 86_400_000) / 60_000;
    const angle = ((utcMinutes + equation + 4 * LONGITUDE) / 4 - 180) * RAD;
    return Math.asin(Math.sin(LATITUDE) * Math.sin(declination)
        + Math.cos(LATITUDE) * Math.cos(declination) * Math.cos(angle)) / RAD;
}

export function solarForQuarter(time, radiation, snowCovered) {
    const exposure = Math.max(0, Math.min(1, (sunElevation(time) - SHADE_BELOW) / (CLEAR_ABOVE - SHADE_BELOW)));
    if (snowCovered === true || exposure === 0) return 0;
    if (!Number.isFinite(radiation)) return undefined;
    return Math.min(SOLAR_LIMIT_KW, SOLAR_SCALE * radiation / 1000 * exposure) * HOURS_PER_QUARTER;
}

function weekend(date) {
    const day = new Date(date).getUTCDay();
    return day === 0 || day === 6;
}

function median(values) {
    values.sort((a, b) => a - b);
    const center = Math.floor(values.length / 2);
    return (values[center] + values[Math.floor((values.length - 1) / 2)]) / 2;
}

function historicPriceProfile(months, start) {
    const first = shiftDate(localDate(start), -56);
    const groups = new Map();
    for (const month of months) {
        for (const { date, quarters } of month.days) {
            if (date < first) continue;
            const dayType = weekend(date);
            for (const { time, minutes, marketCount, price } of quarters) {
                if (time >= start || !marketCount || !Number.isFinite(price)) continue;
                for (const key of [`${minutes}/${dayType}`, minutes]) {
                    if (!groups.has(key)) groups.set(key, []);
                    groups.get(key).push(price);
                }
            }
        }
    }
    return new Map([...groups].filter(([, values]) => values.length >= 3)
        .map(([key, values]) => [key, median(values)]));
}

const energyFields = ['load', 'solar', 'gridIn', 'gridOut', 'batteryIn', 'batteryOut',
    'baseline', 'withBattery', 'savings', 'batterySavings', 'weatherSun'];

function summary(quarters) {
    const sum = (key, divisor = 1) => quarters.every(quarter => Number.isFinite(quarter[key]))
        ? quarters.reduce((total, quarter) => total + quarter[key], 0) / divisor : undefined;
    const totals = Object.fromEntries(energyFields.map(key => [key, sum(key)]));
    const last = quarters.at(-1);
    totals.count = quarters.length;
    totals.marketCount = sum('marketCount');
    totals.price = sum('price', quarters.length);
    totals.weatherTemp = sum('weatherTemp', quarters.length);
    if (Number.isFinite(last.charge)) {
        totals.charge = last.charge;
        totals.minCharge = Math.min(...quarters.map(quarter => quarter.charge));
        totals.maxCharge = Math.max(...quarters.map(quarter => quarter.charge));
    }
    return totals;
}

export function projectEnergy(now, weather, upcoming, months, profiles) {
    const start = Math.floor(now / QUARTER) * QUARTER;
    const end = start + 192 * QUARTER;
    const historicalPrices = historicPriceProfile(months, start);
    const spotPrices = new Map(upcoming.filter(({ price }) => Number.isFinite(price)).map(({ time, price }) => [time, price]));
    let charge;
    for (const month of months) {
        const day = month.days.findLast(({ quarters }) => quarters[0].time < start);
        if (!day) continue;
        charge = day.quarters.findLast(({ time }) => time < start).charge;
        break;
    }

    const days = [];
    for (let date = localDate(start); date <= localDate(end - QUARTER); date = shiftDate(date, 1)) {
        const month = Number(date.slice(5, 7));
        const profile = profiles[month >= 4 && month <= 10 ? 'summer' : 'winter'];
        const remainingToday = quarterTimes(date).filter(({ time }) => time >= start);
        const times = remainingToday.filter(({ time }) => time < end);
        let remainingNight = remainingToday.filter(({ minutes }) => inWindow(minutes, profile.night)).length;
        const quarters = [];
        for (const quarter of times) {
            const { time, minutes } = quarter;
            const [temp, radiation, snow] = weather.quarters?.[time / 1000] ?? [];
            const expected = dailyConsumption(temp);
            const load = Number.isFinite(expected.load) ? expected.load * HOURS_PER_QUARTER / 24 : undefined;
            const solar = solarForQuarter(time, radiation, snow);
            const spot = spotPrices.get(time);
            const price = spot ?? historicalPrices.get(`${minutes}/${weekend(date)}`) ?? historicalPrices.get(minutes);
            const result = {
                ...quarter, count: 1, load, solar, price, marketCount: Number(Number.isFinite(spot)),
                weatherTemp: Number.isFinite(temp) ? temp : undefined,
                weatherSun: Number.isFinite(radiation) ? radiation * HOURS_PER_QUARTER / 1000 : undefined,
                snowUncertain: snow == null && solar > 0,
            };
            if (Number.isFinite(load) && Number.isFinite(price)) result.baseline = load * price;
            if ([load, solar, charge].every(Number.isFinite)) {
                const battery = batteryStep(charge, scheduledBatteryEnergy(minutes, result, charge, remainingNight, profile));
                const net = load - solar - battery.batteryIn + battery.batteryOut;
                Object.assign(result, battery, { gridIn: Math.max(0, net), gridOut: Math.max(0, -net) });
                if (Number.isFinite(price)) {
                    result.withBattery = net * price;
                    result.savings = result.baseline - result.withBattery;
                    result.batterySavings = (battery.batteryIn - battery.batteryOut) * price;
                }
            }
            charge = result.charge;
            if (inWindow(minutes, profile.night)) remainingNight -= 1;
            quarters.push(result);
        }
        days.push({ date, quarters, totals: summary(quarters) });
    }
    return days;
}
