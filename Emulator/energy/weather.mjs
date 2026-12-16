import { QUARTER } from './model.mjs';

const HOUR_MS = 3_600_000;
const decimal = new Intl.NumberFormat('sv-SE', { maximumFractionDigits: 2 });
const temperature = new Intl.NumberFormat('sv-SE', { maximumFractionDigits: 1 });
const timestamp = new Intl.DateTimeFormat('sv-SE', {
    timeZone: 'Europe/Stockholm', weekday: 'short', day: 'numeric', month: 'short',
    hour: '2-digit', minute: '2-digit', timeZoneName: 'shortOffset',
});

export function hourlyWeatherForQuarter(hours, time) {
    const sample = hours.get(Math.floor(time / HOUR_MS) * HOUR_MS / 1000);
    if (!sample) return {};
    const [temp, sunlight] = sample;
    return {
        weatherTemp: Number.isFinite(temp) ? temp : undefined,
        weatherSun: Number.isFinite(sunlight) ? sunlight * QUARTER / HOUR_MS / 1000 : undefined,
    };
}

export function summarizeWeather(hours, quarters) {
    let tempTotal = 0;
    let solarTotal = 0;
    let weatherTempCount = 0;
    let weatherSunCount = 0;
    for (const { time } of quarters) {
        const { weatherTemp, weatherSun } = hourlyWeatherForQuarter(hours, time);
        if (Number.isFinite(weatherTemp)) {
            tempTotal += weatherTemp;
            weatherTempCount += 1;
        }
        if (Number.isFinite(weatherSun)) {
            solarTotal += weatherSun;
            weatherSunCount += 1;
        }
    }
    return {
        weatherTemp: weatherTempCount ? tempTotal / weatherTempCount : undefined,
        weatherSun: weatherSunCount ? solarTotal : undefined,
        weatherTempCount, weatherSunCount,
    };
}

async function requestWeather(path, params) {
    const response = await fetch(`/api/energy/weather/${path}?${new URLSearchParams(params)}`, {
        cache: 'no-store', headers: { 'X-Emulator-Config': 'energy' },
    });
    const data = await response.json();
    if (!response.ok) throw new Error(data.error ?? 'Väderdata är tillfälligt otillgängliga.');
    return data;
}

export function setupWeather(getMonths, onChange, onForecast) {
    const historyButton = document.querySelector('#open-weather-history');
    const forecastButton = document.querySelector('#open-weather-forecast');
    const dialog = document.querySelector('#weather-dialog');
    const title = document.querySelector('#weather-title');
    const historyPanel = document.querySelector('#weather-history-panel');
    const forecastPanel = document.querySelector('#weather-forecast-panel');
    const historyStatus = document.querySelector('#weather-history-status');
    const forecastStatus = document.querySelector('#weather-forecast-status');
    const refreshButton = document.querySelector('#refresh-weather');
    const forecastRows = document.querySelector('#weather-forecast');
    const historicalHours = new Map();
    const periodSummaries = new Map();
    const completeRanges = new Map();
    let refreshing = false;

    function showForecast(data) {
        const rows = document.createDocumentFragment();
        let count = 0;
        for (const [time, [temp, sunlight]] of Object.entries(data.hours)) {
            if (Number.isFinite(temp) && Number.isFinite(sunlight)) count += 1;
            const row = document.createElement('tr');
            const when = document.createElement('th');
            when.scope = 'row';
            when.textContent = timestamp.format(Number(time) * 1000);
            row.append(when);
            for (const [value, format, unit] of [[temp, temperature, '°C'], [sunlight, decimal, 'W/m²']]) {
                const cell = document.createElement('td');
                cell.textContent = Number.isFinite(value) ? `${format.format(value)}\u00a0${unit}` : 'Saknas';
                row.append(cell);
            }
            rows.append(row);
        }
        forecastRows.replaceChildren(rows);
        return count;
    }

    function recalculateWeather(month) {
        for (const day of month.days) periodSummaries.set(day.date, summarizeWeather(historicalHours, day.quarters));
        periodSummaries.set(month.key, summarizeWeather(historicalHours, month.days.flatMap(day => day.quarters)));
    }

    function openWeather(showForecastPanel) {
        title.textContent = showForecastPanel ? 'Väderprognos för 48 timmar' : 'Väderhistorik';
        historyPanel.hidden = showForecastPanel;
        forecastPanel.hidden = !showForecastPanel;
        dialog.showModal();
    }

    async function refresh(force = false) {
        if (refreshing) return;
        const months = getMonths();
        refreshing = true;
        refreshButton.disabled = true;
        historyButton.dataset.state = 'pending';
        historyButton.textContent = 'Kontrollerar väderhistorik';
        historyStatus.textContent = 'Hämtar saknad väderhistorik…';
        forecastButton.dataset.state = 'pending';
        forecastButton.textContent = 'Kontrollerar väderprognos';
        forecastStatus.textContent = 'Hämtar väderprognos…';
        let coverage = '';
        let forecastComplete = false;
        let expectedHours = 0;
        let failedRanges = 0;
        let historyError = '';
        try {
            try {
                const forecast = await requestWeather('forecast', { refresh: force ? 1 : 0 });
                const count = showForecast(forecast);
                onForecast(forecast);
                forecastComplete = count === 48 && !forecast.stale && !forecast.error;
                coverage = count === 48 ? 'Prognos för 48 timmar.' : `Kompletta värden för ${count} av 48 prognostimmar.`;
                if (forecast.error) coverage += ` ${forecast.error}`;
                if (forecast.stale && Object.keys(forecast.hours).length) coverage += ' Visar senast hämtade prognos.';
            } catch (error) {
                coverage = error.message;
                forecastRows.replaceChildren();
                onForecast({ error: coverage });
            }
            forecastButton.dataset.state = forecastComplete ? 'ok' : 'missing';
            forecastButton.textContent = forecastComplete ? 'Väderprognos klar' : 'Väderprognos ofullständig';
            forecastStatus.textContent = coverage;
            for (const month of months) {
                const from = month.days[0].date;
                const to = month.days.at(-1).date;
                const key = `${from}/${to}`;
                if (completeRanges.has(key)) {
                    expectedHours += completeRanges.get(key);
                    continue;
                }
                try {
                    const data = await requestWeather('history', { from, to });
                    const hours = Object.entries(data.hours);
                    expectedHours += data.expected;
                    for (const [time, sample] of hours) historicalHours.set(Number(time), sample);
                    if (month !== months[0] && hours.length === data.expected
                            && hours.every(([, sample]) => sample.every(Number.isFinite))) {
                        completeRanges.set(key, data.expected);
                    }
                    recalculateWeather(month);
                    if (hours.length) onChange();
                    if (data.error) historyError = data.error;
                } catch (error) {
                    failedRanges += 1;
                    historyError = error.message;
                }
            }
            const completeHours = [...historicalHours.values()].filter(sample => sample.every(Number.isFinite)).length;
            const historyComplete = !failedRanges && !historyError && completeHours === expectedHours;
            historyButton.dataset.state = historyComplete ? 'ok' : 'missing';
            historyButton.textContent = historyComplete ? 'Väderhistorik komplett' : 'Väderhistorik ofullständig';
            const historyCoverage = failedRanges ? `Historik för ${completeHours} timmar.`
                : `Historik för ${completeHours} av ${expectedHours} timmar.`;
            historyStatus.textContent = [historyCoverage, historyError].filter(Boolean).join(' ');
        } finally {
            refreshing = false;
            refreshButton.disabled = false;
        }
    }

    historyButton.addEventListener('click', () => openWeather(false));
    forecastButton.addEventListener('click', () => openWeather(true));
    refreshButton.addEventListener('click', () => refresh(true));
    return {
        refresh,
        get: (level, id) => level === 2 ? hourlyWeatherForQuarter(historicalHours, id) : periodSummaries.get(id) ?? {},
    };
}
