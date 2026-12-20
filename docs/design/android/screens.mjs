const icons = {
    activity: '<path d="M3 12h4l3-7 4 14 3-7h4"/>',
    arrowLeft: '<path d="m12 19-7-7 7-7M5 12h14"/>',
    arrowRight: '<path d="M5 12h14m-7-7 7 7-7 7"/>',
    check: '<path d="m5 12 4 4L19 6"/>',
    chevron: '<path d="m9 18 6-6-6-6"/>',
    circleAlert: '<circle cx="12" cy="12" r="9"/><path d="M12 8v4m0 4h.01"/>',
    close: '<path d="m6 6 12 12M18 6 6 18"/>',
    gauge: '<path d="M20.5 16a9 9 0 1 0-17 0l1.5 2h14l1.5-2ZM12 14l4-4"/>',
    info: '<circle cx="12" cy="12" r="9"/><path d="M12 11v5m0-8h.01"/>',
    loader: '<path opacity=".25" d="M20 12a8 8 0 1 1-8-8"/><path d="M12 4a8 8 0 0 1 8 8"/>',
    moon: '<path d="M20 15.5A8.5 8.5 0 0 1 8.5 4 8.5 8.5 0 1 0 20 15.5Z"/>',
    refresh: '<path d="M20 7v5h-5M4 17v-5h5m10.4-1.2A7.5 7.5 0 0 0 6 7m-1.4 6.2A7.5 7.5 0 0 0 18 17"/>',
    settings: '<path d="M10.1 3h3.8l.6 2.3 1.6.9 2.3-.6 1.9 3.3-1.7 1.7v1.8l1.7 1.7-1.9 3.3-2.3-.6-1.6.9-.6 2.3h-3.8l-.6-2.3-1.6-.9-2.3.6-1.9-3.3 1.7-1.7v-1.8L3.7 9l1.9-3.3 2.3.6 1.6-.9.6-2.4Z"/><circle cx="12" cy="11.5" r="2.8"/>',
    smartphone: '<rect x="7" y="3" width="10" height="18" rx="2"/><path d="M11 17.5h2"/>',
    sun: '<circle cx="12" cy="12" r="4"/><path d="M12 2v2m0 16v2M2 12h2m16 0h2M4.9 4.9l1.4 1.4m11.4 11.4 1.4 1.4m0-14.2-1.4 1.4M6.3 17.7l-1.4 1.4"/>',
    usb: '<path d="M12 22V4m-3 3 3-3 3 3M12 17c0-3 5-1 5-6m-5 7c0-3-5-1-5-6"/><rect x="15.5" y="8" width="3" height="3" rx=".4"/><circle cx="7" cy="10.5" r="1.5"/>',
    wifi: '<path d="M3 9a14 14 0 0 1 18 0M6.5 12.5a8.5 8.5 0 0 1 11 0M10 16a3 3 0 0 1 4 0m-2 3h.01"/>',
};

function icon(name, size = 20) {
    return `<svg class="xs-icon" width="${size}" height="${size}" viewBox="0 0 24 24"
        fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="round"
        stroke-linejoin="round" aria-hidden="true">${icons[name]}</svg>`;
}

export function mark() {
    return `<svg width="22" height="22" viewBox="0 0 24 24" fill="none" stroke="currentColor"
            stroke-width="1.55" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">
            <path d="M5 14H3.8a1.3 1.3 0 0 1-1.3-1.3V5.8a1.3 1.3 0 0 1 1.3-1.3h13.4a1.3 1.3 0 0 1 1.3 1.3V8M5 17h5"/>
            <rect x="11.4" y="9.3" width="9.4" height="11" rx="1.7"/>
            <path d="M14.9 17.8h2.5"/>
        </svg>`;
}

function statusBar() {
    return `<div class="xs-system" aria-label="9:41, full signal and battery">
        <span>9:41</span>
        <div class="xs-system-icons" aria-hidden="true">
            <svg width="16" height="16" viewBox="0 0 16 16" fill="none">
                <path d="M1.2 5.4a10.7 10.7 0 0 1 13.6 0L8 13.5Z" fill="currentColor"/>
            </svg>
            <svg width="14" height="14" viewBox="0 0 14 14" fill="currentColor">
                <path d="M1 12.5h12v-12Z"/>
            </svg>
            <svg width="11" height="16" viewBox="0 0 11 16" fill="currentColor">
                <path d="M4 2V1h3v1h1.1a1 1 0 0 1 1 1v10.3a1 1 0 0 1-1 1H2.9a1 1 0 0 1-1-1V3a1 1 0 0 1 1-1Z"/>
            </svg>
        </div>
    </div>`;
}

function iconButton(label, symbol) {
    return `<button type="button" class="xs-icon-button" aria-label="${label}">${icon(symbol)}</button>`;
}

function appBar(settings = false) {
    const contents = settings
        ? `<div class="xs-brand">${iconButton('Go back', 'arrowLeft')}<span>Settings</span></div>`
        : `<div class="xs-brand"><span class="xs-mark">${mark()}</span><span>XiaScreen</span></div>${iconButton('Settings', 'settings')}`;
    return `<header class="xs-appbar${settings ? ' xs-appbar-back' : ''}">${contents}</header>`;
}

function gestureBar() {
    return '<div class="xs-gesture" aria-hidden="true"><span></span></div>';
}

function button(label, variant = 'primary', symbol = '', {disabled = false, trailing = false} = {}) {
    const artwork = symbol ? icon(symbol, 18) : '';
    return `<button type="button" class="xs-button xs-button-${variant}"${disabled ? ' disabled' : ''}>
        ${trailing ? '' : artwork}<span>${label}</span>${trailing ? artwork : ''}
    </button>`;
}

function badge(label, tone = 'neutral', symbol = '') {
    return `<span class="xs-badge xs-badge-${tone}">
        ${symbol ? icon(symbol, 14) : '<span class="xs-badge-dot" aria-hidden="true"></span>'}${label}
    </span>`;
}

function transportSelector(selected) {
    const options = [
        ['usb', 'USB cable', 'usb'],
        ['wifi', 'Wi-Fi', 'wifi'],
    ];
    return `<div class="xs-segmented" role="radiogroup" aria-label="Setup method">
        ${options.map(([id, label, symbol]) => `<button type="button" role="radio"
            aria-checked="${id === selected}">${icon(symbol, 19)}<span>${label}</span></button>`).join('')}
    </div>`;
}

function heading(title, description) {
    return `<div class="xs-heading"><h1>${title}</h1><p>${description}</p></div>`;
}

function settingRow(label, description, symbol, options = {}) {
    const {selected = false, radio = false} = options;
    return `<button type="button" class="xs-setting-row"${radio ? ` role="radio" aria-checked="${selected}"` : ''}>
        ${icon(symbol)}<span class="xs-setting-copy"><strong>${label}</strong>${description ? `<small>${description}</small>` : ''}</span>
        ${radio ? `<span class="xs-radio${selected ? ' xs-radio-checked' : ''}" aria-hidden="true"></span>` : icon('chevron', 17)}
    </button>`;
}

function metricList(metrics) {
    return `<dl class="xs-metric-list">${metrics.map(([label, value]) => `
        <div class="xs-metric"><dt>${label}</dt><dd>${value}</dd></div>`).join('')}
    </dl>`;
}

function alert(title, description, tone = 'warning') {
    return `<div class="xs-alert xs-alert-${tone}">
        ${icon(tone === 'warning' ? 'circleAlert' : 'info', 20)}
        <div><strong>${title}</strong><p>${description}</p></div>
    </div>`;
}

function stepList(steps) {
    return `<ol class="xs-steps">${steps.map(([title, description, state], index) => {
        const artwork = state === 'done' ? icon('check', 15)
            : state === 'current' ? icon('loader', 17) : String(index + 1);
        return `<li class="xs-step${state ? ` xs-step-${state}` : ''}"${state === 'current' ? ' aria-current="step"' : ''}>
            <span class="xs-step-number" aria-hidden="true">${artwork}</span>
            <div><strong>${title}</strong><p>${description}</p></div>
        </li>`;
    }).join('')}</ol>`;
}

function connectionArtwork(method) {
    const wifi = method === 'wifi';
    const connecting = method === 'checking';
    const wire = wifi
        ? `<path d="M122 68H223" stroke-dasharray="2 6" class="xs-art-faint"/>
            <circle cx="172" cy="63" r="18" class="xs-art-accent-fill" stroke="none"/>
            <g class="xs-art-accent">
                <path d="M162 61a15 15 0 0 1 20 0m-16 4a9 9 0 0 1 12 0m-8 4a3 3 0 0 1 4 0m-2 3h.01"/>
            </g>`
        : `<path d="M102 95v9a10 10 0 0 0 10 10h87a10 10 0 0 0 10-10v-7a8 8 0 0 1 8-8h16" class="xs-art-accent"/>
            <path d="M109 92h-14v4h14Zm124-7h8v8h-8Z" class="xs-art-accent xs-art-accent-fill"/>
            ${connecting ? `<circle cx="164" cy="114" r="9" class="xs-art-accent xs-art-paper-fill"/>
                <path d="M164 109a5 5 0 0 1 5 5" class="xs-art-accent"/>` : ''}`;
    return `<figure class="xs-art" aria-label="Phone and PC connected by ${wifi ? 'Wi-Fi' : 'a USB data cable'}">
        <svg viewBox="0 0 356 130" fill="none" stroke-width="1.65" stroke-linecap="round"
            stroke-linejoin="round" aria-hidden="true">
            <path class="xs-art-lines" d="M20 42h17m-17 30h26m-22 30h23m252-65h31m-27 30h33m-36 32h26M29 27v82m296-82v82"/>
            <circle cx="101" cy="60" r="42" class="xs-art-halo" stroke="none"/>
            <circle cx="260" cy="60" r="49" class="xs-art-halo" stroke="none"/>
            <g class="xs-art-outline">
                <rect x="80" y="27" width="44" height="65" rx="8" class="xs-art-paper-fill"/>
                <path d="M98 33h8m-8 53h8" class="xs-art-faint"/>
                <rect x="86" y="39" width="32" height="40" rx="3" class="xs-art-panel-fill xs-art-faint"/>
                <rect x="219" y="31" width="82" height="54" rx="6" class="xs-art-paper-fill"/>
                <rect x="225" y="37" width="70" height="38" rx="2" class="xs-art-panel-fill xs-art-faint"/>
                <path d="M260 85v11m-12 0h24"/>
            </g>
            <path class="xs-art-faint" d="M252 54h16m-16 5h11m-65 8h.01m-52 0h.01"/>
            <path class="xs-art-accent" d="m94 60 5 5 10-10"/>
            ${wire}
        </svg>
    </figure>`;
}

const setupContent = {
    usb: {
        title: 'Connect your phone',
        description: 'Connect by USB to mirror to your PC.',
        steps: [
            ['Start XiaScreen on your PC', 'Open 127.0.0.1:8765 in your PC browser.'],
            ['Plug in a USB data cable', 'Keep your phone unlocked.'],
            ['Allow USB debugging', 'Enable it in Developer options, then approve this PC.'],
        ],
    },
    wifi: {
        title: 'Set up Wi-Fi',
        description: 'Switch to Wi-Fi after connecting by USB.',
        steps: [
            ['Connect over USB first', 'Wait for the stream to appear on your PC.'],
            ['Join a trusted network', 'Use the same network on both devices.'],
            ['Select “Switch to Wi-Fi” on your PC', 'Wait for confirmation before unplugging.'],
        ],
    },
};

function setup(method) {
    const {title, description, steps} = setupContent[method];
    return `<main class="xs-main xs-setup">
        ${heading(title, description)}
        ${connectionArtwork(method)}
        ${transportSelector(method)}
        ${stepList(steps)}
        <div class="xs-actions">
            ${button('Check connection', 'primary', 'arrowRight', {trailing: true})}
            ${button('Troubleshooting', 'ghost')}
        </div>
    </main>`;
}

function checking() {
    return `<main class="xs-main xs-checking">
        ${heading('Checking connection', 'Keep the cable connected while XiaScreen looks for your PC.')}
        ${connectionArtwork('checking')}
        <section class="xs-card xs-progress" aria-label="Connection check progress">
            <div class="xs-card-heading"><h2>Connection check</h2>${badge('Checking', 'neutral', 'loader')}</div>
            ${stepList([
                ['USB selected', 'You chose to connect by cable.', 'done'],
                ['Looking for your PC', 'Waiting for XiaScreen to respond.', 'current'],
                ['Check the stream', 'Next, verify that video is reaching the PC.', 'pending'],
            ])}
        </section>
        <div class="xs-actions">
            ${button('Checking connection…', 'primary', 'loader', {disabled: true})}
            ${button('Back to setup', 'ghost', 'arrowLeft')}
        </div>
    </main>`;
}

function recovery() {
    return `<main class="xs-main xs-recovery">
        ${heading('PC connection lost', 'Your phone can’t reach XiaScreen on your PC.')}
        ${alert('Check your USB connection', 'Reconnect the data cable, unlock your phone and make sure XiaScreen is open on your PC.')}
        <section class="xs-card xs-stream-details">
            <div class="xs-card-heading"><h2>Stream status</h2>${badge('Unavailable', 'warning', 'circleAlert')}</div>
            ${metricList([
                ['Connection', '—'],
                ['Resolution', '—'],
                ['Incoming rate', '—'],
                ['Video codec', '—'],
                ['Audio codec', '—'],
            ])}
        </section>
        <div class="xs-actions">
            ${button('Retry connection', 'primary', 'refresh')}
            ${button('Back to setup', 'ghost', 'arrowLeft')}
        </div>
    </main>`;
}

function sparkline() {
    const rate = [59.4, 59.7, 59.6, 59.9, 59.7, 59.8, 60, 59.8, 59.7, 59.9, 59.8, 59.9];
    const plotWidth = 302;
    const coordinates = rate.map((sample, index) => [
        index * (plotWidth / (rate.length - 1)) + 2,
        44 - (sample - 59) * 30,
    ]);
    const line = coordinates.map(pair => pair.map(value => value.toFixed(2)).join(',')).join(' ');
    const [lastX, lastY] = coordinates.at(-1);
    return `<div class="xs-chart">
        <svg viewBox="0 0 306 52" role="img" aria-label="Incoming frame rate over the last 12 seconds, 59.4 to 60 frames per second"
            preserveAspectRatio="none">
            <path d="M2 15h302m-302 15h302M2 45h302" class="xs-chart-guides"/>
            <polygon points="2,45 ${line} 304,45" class="xs-chart-fill"/>
            <polyline points="${line}" class="xs-chart-line"/>
            <circle cx="${lastX}" cy="${lastY}" r="2.8" class="xs-chart-point"/>
        </svg>
        <div class="xs-chart-labels"><span>12 seconds ago</span><span>Now</span></div>
    </div>`;
}

function liveContent() {
    return `<main class="xs-main xs-live">
        ${heading('Streaming', 'Your PC is receiving this phone’s screen.')}
        <section class="xs-card xs-rate-card">
            <div class="xs-card-heading xs-rate-heading">
                <div class="xs-rate-label">${icon('activity', 18)}<h2>Incoming rate</h2></div>
                ${badge('Live', 'success')}
            </div>
            <div class="xs-rate-value">59.9 <span>fps</span></div>
            <p>Frames received by your PC each second</p>
            ${sparkline()}
        </section>
        <section class="xs-card xs-stream-details">
            <div class="xs-card-heading"><h2>Stream details</h2></div>
            ${metricList([
                ['Connection', `${icon('usb', 15)} USB`],
                ['Resolution', '1920 × 1080'],
                ['Video codec', 'H.264'],
                ['Audio codec', 'Opus'],
            ])}
        </section>
        <div class="xs-actions">
            ${button('View diagnostics', 'primary', 'gauge')}
            ${button('Connection settings', 'ghost', 'chevron', {trailing: true})}
        </div>
    </main>`;
}

function diagnosticsSheet() {
    return `<div class="xs-scrim"></div>
        <section class="xs-sheet" role="dialog" aria-modal="true" aria-label="Stream diagnostics">
            <div class="xs-sheet-grip" aria-hidden="true"></div>
            <div class="xs-sheet-heading">
                <div><h2>Stream diagnostics</h2><p>Current session · PC receiver</p></div>
                ${iconButton('Close diagnostics', 'close')}
            </div>
            <div class="xs-sheet-metrics">
                ${metricList([
                    ['Incoming video rate', '59.9 fps'],
                    ['Video frames received', '7,188'],
                    ['Video data received', '122.4 MB'],
                    ['Audio packets received', '6,000'],
                    ['Audio data received', '2.4 MB'],
                    ['Connected viewers', '1'],
                ])}
            </div>
            ${button('Done', 'primary')}
            ${gestureBar()}
        </section>`;
}

function settings() {
    return `<main class="xs-main xs-settings">
        ${heading('Preferences', 'Customize the app and revisit connection setup.')}
        <section class="xs-settings-section">
            <h2>Appearance</h2>
            <div class="xs-card xs-setting-group" role="radiogroup" aria-label="Theme">
                ${settingRow('System', 'Match your Android theme', 'smartphone', {radio: true})}
                ${settingRow('Light', '', 'sun', {radio: true})}
                ${settingRow('Dark', '', 'moon', {radio: true, selected: true})}
            </div>
        </section>
        <section class="xs-settings-section">
            <h2>Connection setup</h2>
            <div class="xs-card xs-setting-group">
                ${settingRow('USB cable', 'Set up a wired connection', 'usb')}
                ${settingRow('Wi-Fi', 'Start wired, then switch on your PC', 'wifi')}
                ${settingRow('Troubleshooting', 'Cable, debugging and PC checks', 'circleAlert')}
            </div>
        </section>
    </main>`;
}

const screenContent = {
    usb: () => setup('usb'),
    wifi: () => setup('wifi'),
    checking,
    recovery,
    live: liveContent,
    liveDark: liveContent,
    diagnostics: liveContent,
    settings,
};

export function screen(id) {
    if (!Object.hasOwn(screenContent, id)) {
        throw new RangeError(`Unknown Android design screen: ${id}`);
    }
    const dark = id === 'liveDark' || id === 'settings';
    const sheet = id === 'diagnostics';
    return `<div class="xs xs-phone${dark ? ' xs-dark' : ''}${sheet ? ' xs-with-sheet' : ''}" data-screen="${id}">
        <div class="xs-phone-base"${sheet ? ' inert aria-hidden="true"' : ''}>
            ${statusBar()}
            ${appBar(id === 'settings')}
            ${screenContent[id]()}
            ${gestureBar()}
        </div>
        ${sheet ? diagnosticsSheet() : ''}
    </div>`;
}

function specimen(title, guidance, samples) {
    return `<section class="xs-specimen"><h3>${title}</h3>${samples}<p class="xs-usage">${guidance}</p></section>`;
}

export function kit() {
    return `<div class="xs xs-kit">
        ${specimen('Buttons', 'Use one primary action per screen.', `<div class="xs-kit-stack xs-kit-buttons">
            <div class="xs-kit-example"><span>Primary</span>${button('Check connection', 'primary', 'arrowRight', {trailing: true})}</div>
            <div class="xs-kit-example"><span>Outline</span>${button('Back to setup', 'outline', 'arrowLeft')}</div>
            <div class="xs-kit-example"><span>Ghost</span>${button('Troubleshooting', 'ghost')}</div>
        </div>`)}
        ${specimen('Status badges', 'Use a text label with each color. Announce a change of state once.', `<div class="xs-kit-badges">
            <div>${badge('Live', 'success')}<span>The PC is receiving video frames.</span></div>
            <div>${badge('Checking', 'neutral', 'loader')}<span>Waiting for the PC to respond.</span></div>
            <div>${badge('Unavailable', 'warning', 'circleAlert')}<span>The phone has lost contact with the PC.</span></div>
        </div>`)}
        ${specimen('Transport selector', 'Selecting a method changes the guide. The PC viewer initiates the Wi-Fi handoff.', `<div class="xs-kit-stack">
            <div class="xs-kit-example"><span>USB selected</span>${transportSelector('usb')}</div>
            <div class="xs-kit-example"><span>Wi-Fi selected</span>${transportSelector('wifi')}</div>
        </div>`)}
        ${specimen('Metric rows', 'Right-align readings and units. Replace stale values with a dash.', `<div class="xs-card xs-stream-details">${metricList([
            ['Resolution', '1920 × 1080'], ['Incoming rate', '59.9 fps'], ['Video codec', 'H.264'], ['Audio codec', 'Opus'],
        ])}</div>`)}
        ${specimen('Settings rows', 'Make the entire row tappable. A chevron opens the next screen.', `<div class="xs-card xs-setting-group">
            ${settingRow('System', 'Match your Android theme', 'smartphone', {radio: true, selected: true})}
            ${settingRow('USB cable', 'Set up a wired connection', 'usb')}
        </div>`)}
        ${specimen('Inline alerts', 'Keep the next step visible until the problem is resolved.', `<div class="xs-kit-stack">
            ${alert('Check your USB connection', 'Reconnect the cable and unlock your phone.')}
            ${alert('Start with USB', 'Switch to Wi-Fi from the PC viewer.', 'info')}
        </div>`)}
    </div>`;
}

export const css = `
.xs {
    --bg: #fafafa;
    --surface: #fff;
    --fg: #18181b;
    --muted: #52525b;
    --quiet: #62626c;
    --border: #e4e4e7;
    --subtle: #f4f4f5;
    --disabled: #e9e9ed;
    --primary: #18181b;
    --primary-fg: #fff;
    --focus: #52525b;
    --ok: #047857;
    --ok-wash: #e9f7ef;
    --ok-border: #cbe8db;
    --warning: #92400e;
    --warning-wash: #fff6e5;
    --warning-border: #f1d7ae;
    --art-outline: #52525b;
    --art-faint: #b4b4bc;
    --art-lines: #dedee3;
    --art-halo: #ededf0;
    background: var(--bg);
    color: var(--fg);
    font-family: "Inter", "Adwaita Sans", sans-serif;
    font-size: 14px;
    line-height: 1.45;
    text-align: left;
    color-scheme: light;
    print-color-adjust: exact;
    -webkit-print-color-adjust: exact;
}
.xs.xs-dark {
    --bg: #101012;
    --surface: #18181b;
    --fg: #fafafa;
    --muted: #afafb8;
    --quiet: #a3a3ae;
    --border: #303036;
    --subtle: #222227;
    --disabled: #28282e;
    --primary: #fafafa;
    --primary-fg: #18181b;
    --focus: #a1a1aa;
    --ok: #6ee7b7;
    --ok-wash: #142c24;
    --ok-border: #214839;
    --warning: #f8bd76;
    --warning-wash: #312217;
    --warning-border: #593a23;
    color-scheme: dark;
}
.xs, .xs *, .xs *::before, .xs *::after { box-sizing: border-box; }
.xs :where(h1,h2,h3,p,ol,dl,dd,figure) { margin: 0; }
.xs button { font: inherit; color: inherit; cursor: pointer; }
.xs button:disabled { cursor: default; }
.xs button:focus-visible { outline: 2px solid var(--focus); outline-offset: 2px; }
.xs .xs-icon { display: inline-block; flex: none; vertical-align: middle; }
.xs.xs-phone { position: relative; width: 390px; height: 844px; overflow: hidden; isolation: isolate; }
.xs .xs-phone-base { height: 100%; display: flex; flex-direction: column; }
.xs .xs-system {
    display: flex; justify-content: space-between; align-items: center; flex: 0 0 38px;
    padding: 1px 24px 0; font-size: 13px; line-height: 1; font-weight: 650;
    font-variant-numeric: tabular-nums;
}
.xs .xs-system-icons { display: flex; gap: 4px; align-items: center; }
.xs .xs-appbar {
    display: flex; align-items: center; justify-content: space-between; flex: 0 0 58px;
    padding: 0 16px; border-bottom: 1px solid var(--border);
}
.xs .xs-appbar-back { padding-left: 8px; }
.xs .xs-brand { display: flex; align-items: center; gap: 10px; font-size: 19px; font-weight: 670; letter-spacing: -.45px; }
.xs .xs-mark {
    display: grid; place-items: center; width: 34px; height: 34px;
    border-radius: 8px; background: var(--primary); color: var(--primary-fg);
}
.xs .xs-icon-button {
    display: grid; place-items: center; width: 48px; height: 48px; padding: 0;
    border: 1px solid transparent; border-radius: 8px; background: transparent;
}
.xs .xs-gesture { flex: 0 0 28px; display: grid; place-items: center; padding-top: 2px; }
.xs .xs-gesture span { width: 108px; height: 4px; border-radius: 4px; background: var(--fg); }
.xs .xs-main {
    flex: 1; min-height: 0; display: flex; flex-direction: column;
    gap: 16px; padding: 22px 16px 8px;
}
.xs .xs-main > * { flex-shrink: 0; }
.xs .xs-heading h1 { font-size: 24px; font-weight: 695; line-height: 1.2; letter-spacing: -.6px; }
.xs .xs-heading p { margin-top: 7px; font-size: 16px; line-height: 1.5; color: var(--muted); }
.xs .xs-actions { display: grid; gap: 4px; margin-top: auto; }
.xs .xs-button {
    display: flex; align-items: center; justify-content: center; gap: 8px;
    min-height: 48px; padding: 8px 12px; border: 1px solid transparent; border-radius: 8px;
    background: transparent; font-size: 14px; font-weight: 640; line-height: 1.3;
}
.xs .xs-button-primary { background: var(--primary); color: var(--primary-fg); }
.xs .xs-button-outline { background: var(--surface); border-color: var(--border); }
.xs .xs-button-ghost { color: var(--muted); }
.xs .xs-button:disabled { background: var(--disabled); color: var(--quiet); }
.xs .xs-segmented {
    display: grid; grid-template-columns: 1fr 1fr; gap: 4px; padding: 3px;
    border: 1px solid var(--border); border-radius: 11px; background: var(--subtle);
}
.xs .xs-segmented button {
    display: flex; align-items: center; justify-content: center; gap: 7px;
    min-height: 48px; border: 1px solid transparent; border-radius: 8px;
    background: transparent; color: var(--muted); font-size: 14px; font-weight: 590;
}
.xs .xs-segmented button[aria-checked="true"] {
    background: var(--surface); border-color: var(--border); color: var(--fg);
    box-shadow: 0 1px 1px rgb(0 0 0 / .04); font-weight: 680;
}
.xs .xs-art {
    display: grid; align-items: center; width: 100%; height: 136px;
    border: 1px solid var(--border); border-radius: 12px; background: var(--subtle);
}
.xs .xs-art svg { display: block; width: 100%; height: 130px; }
.xs .xs-art-outline { stroke: var(--art-outline); }
.xs .xs-art-faint { stroke: var(--art-faint); }
.xs .xs-art-lines { stroke: var(--art-lines); }
.xs .xs-art-halo { fill: var(--art-halo); }
.xs .xs-art-accent { stroke: var(--ok); }
.xs .xs-art-accent-fill { fill: var(--ok-wash); }
.xs .xs-art-paper-fill { fill: var(--surface); }
.xs .xs-art-panel-fill { fill: var(--subtle); }
.xs .xs-setup .xs-steps { padding: 2px 4px 0; }
.xs .xs-steps { list-style: none; padding: 0; display: grid; gap: 1px; }
.xs .xs-step {
    position: relative; display: grid; grid-template-columns: 28px 1fr; align-items: start;
    min-height: 57px; gap: 11px;
}
.xs .xs-step:not(:last-child)::before {
    content: ""; position: absolute; left: 13.5px; top: 32px; bottom: 4px;
    width: 1px; background: var(--border);
}
.xs .xs-step-number {
    display: grid; place-items: center; width: 28px; height: 28px;
    background: var(--surface); border: 1px solid var(--border); border-radius: 50%;
    font-size: 12px; font-weight: 670; font-variant-numeric: tabular-nums;
}
.xs .xs-step strong, .xs .xs-alert strong { display: block; margin-top: 1px; font-size: 14px; line-height: 1.4; font-weight: 680; }
.xs .xs-step p, .xs .xs-alert p { margin-top: 2px; font-size: 13px; line-height: 1.45; color: var(--muted); }
.xs .xs-step-done .xs-step-number {
    color: var(--ok); background: var(--ok-wash); border-color: var(--ok-border);
}
.xs .xs-step-current .xs-step-number {
    color: var(--primary-fg); background: var(--primary); border-color: var(--primary);
}
.xs .xs-step-pending strong, .xs .xs-step-pending .xs-step-number { color: var(--muted); }
.xs .xs-card { border: 1px solid var(--border); border-radius: 12px; background: var(--surface); }
.xs .xs-card-heading { display: flex; align-items: center; justify-content: space-between; gap: 8px; }
.xs .xs-card-heading h2, .xs .xs-settings-section h2 { font-size: 15px; line-height: 1.35; font-weight: 690; }
.xs .xs-progress { padding: 15px 15px 10px; }
.xs .xs-progress .xs-card-heading { margin-bottom: 18px; }
.xs .xs-progress .xs-step:last-child { min-height: 49px; }
.xs .xs-badge {
    display: inline-flex; flex: none; align-items: center; justify-content: center; gap: 5px;
    min-height: 26px; padding: 3px 8px; border: 1px solid var(--border); border-radius: 99px;
    font-size: 11px; font-weight: 670; line-height: 1.2; white-space: nowrap;
}
.xs .xs-badge-neutral { color: var(--muted); background: var(--subtle); }
.xs .xs-badge-success { color: var(--ok); background: var(--ok-wash); border-color: var(--ok-border); }
.xs .xs-badge-warning { color: var(--warning); background: var(--warning-wash); border-color: var(--warning-border); }
.xs .xs-badge-dot { width: 6px; height: 6px; background: currentColor; border-radius: 50%; }
.xs .xs-alert {
    display: grid; grid-template-columns: 20px 1fr; align-items: start; gap: 10px; padding: 13px;
    color: var(--muted); background: var(--subtle); border: 1px solid var(--border); border-radius: 12px;
}
.xs .xs-alert-warning { color: var(--warning); background: var(--warning-wash); border-color: var(--warning-border); }
.xs .xs-alert p { color: inherit; }
.xs .xs-alert strong { margin-top: 0; }
.xs .xs-alert .xs-icon { margin-top: 1px; }
.xs .xs-recovery .xs-stream-details { margin-top: 2px; }
.xs .xs-rate-card { padding: 15px 15px 13px; }
.xs .xs-rate-label { display: flex; align-items: center; gap: 8px; }
.xs .xs-rate-label .xs-icon { color: var(--ok); }
.xs .xs-rate-value {
    margin-top: 9px; font-size: 53px; letter-spacing: -2.9px; line-height: 1.22;
    font-weight: 700; font-variant-numeric: tabular-nums;
}
.xs .xs-rate-value span { font-size: 20px; letter-spacing: -.2px; font-weight: 570; color: var(--muted); }
.xs .xs-rate-card p { margin-top: 6px; color: var(--muted); font-size: 13px; }
.xs .xs-chart { margin-top: 9px; }
.xs .xs-chart svg { width: 100%; height: 60px; display: block; }
.xs .xs-chart-guides { stroke: var(--border); stroke-width: 1; stroke-dasharray: 2 4; }
.xs .xs-chart-fill { fill: var(--ok-wash); }
.xs .xs-chart-line {
    fill: none; stroke: var(--ok); stroke-width: 1.7; stroke-linecap: round;
    stroke-linejoin: round; vector-effect: non-scaling-stroke;
}
.xs .xs-chart-point { fill: var(--ok); }
.xs .xs-chart-labels {
    display: flex; justify-content: space-between; gap: 8px; margin-top: 1px;
    color: var(--quiet); font-size: 11px;
}
.xs .xs-stream-details { padding: 0 15px 3px; }
.xs .xs-stream-details .xs-card-heading { padding: 13px 0 7px; }
.xs .xs-metric {
    display: flex; justify-content: space-between; align-items: center; gap: 10px;
    min-height: 38px; padding: 7px 0; font-size: 13px; line-height: 1.35;
}
.xs .xs-metric + .xs-metric { border-top: 1px solid var(--border); }
.xs .xs-metric dt { color: var(--muted); }
.xs .xs-metric dd {
    display: flex; gap: 5px; align-items: center; font-weight: 645;
    font-variant-numeric: tabular-nums; text-align: right; white-space: nowrap;
}
.xs .xs-metric dd .xs-icon { color: var(--muted); }
.xs .xs-scrim { position: absolute; inset: 0; z-index: 1; background: rgb(9 9 11 / .44); }
.xs .xs-sheet {
    position: absolute; z-index: 2; right: 0; bottom: 0; left: 0;
    padding: 12px 16px 0; background: var(--surface);
    border: 1px solid var(--border); border-radius: 22px 22px 0 0;
}
.xs .xs-sheet-grip { width: 32px; height: 4px; margin: 0 auto 14px; border-radius: 9px; background: #b4b4bc; }
.xs .xs-sheet-heading { display: flex; justify-content: space-between; align-items: center; gap: 8px; }
.xs .xs-sheet-heading h2 { font-size: 24px; font-weight: 695; line-height: 1.2; letter-spacing: -.6px; }
.xs .xs-sheet-heading p { margin-top: 4px; font-size: 13px; color: var(--muted); }
.xs .xs-sheet-heading .xs-icon-button { background: var(--subtle); border-color: var(--border); }
.xs .xs-sheet-metrics { margin: 14px 0 16px; border-top: 1px solid var(--border); border-bottom: 1px solid var(--border); }
.xs .xs-sheet-metrics .xs-metric { min-height: 42px; }
.xs .xs-sheet > .xs-button { width: 100%; }
.xs .xs-sheet .xs-gesture { height: 32px; margin-top: 3px; }
.xs .xs-settings { gap: 24px; }
.xs .xs-settings-section h2 { margin-bottom: 8px; }
.xs .xs-setting-group { padding: 0 12px; }
.xs .xs-setting-row {
    display: flex; align-items: center; gap: 10px; width: 100%; min-height: 52px;
    padding: 10px 2px; border: 0; background: transparent; text-align: left;
}
.xs .xs-setting-row + .xs-setting-row { border-top: 1px solid var(--border); }
.xs .xs-setting-row > .xs-icon { color: var(--muted); }
.xs .xs-setting-copy { flex: 1; min-width: 0; }
.xs .xs-setting-copy strong { display: block; font-size: 14px; line-height: 1.35; font-weight: 660; }
.xs .xs-setting-copy small { display: block; margin-top: 3px; font-size: 12px; line-height: 1.35; color: var(--muted); }
.xs .xs-radio {
    display: grid; place-items: center; width: 19px; height: 19px; flex: 0 0 19px;
    border: 1px solid var(--quiet); border-radius: 50%;
}
.xs .xs-radio-checked { border-color: var(--fg); }
.xs .xs-radio-checked::after { content: ""; width: 9px; height: 9px; border-radius: 50%; background: var(--fg); }
.xs.xs-kit {
    display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); grid-template-rows: 1fr 1fr;
    gap: 16px; width: 1100px; height: 670px; padding: 16px;
}
.xs .xs-specimen {
    min-width: 0; padding: 19px; display: flex; flex-direction: column; gap: 12px;
    background: var(--surface); border: 1px solid var(--border); border-radius: 12px;
}
.xs .xs-usage { font-size: 12px; color: var(--muted); line-height: 1.4; margin-top: auto; }
.xs .xs-specimen h3 { margin-bottom: 4px; font-size: 16px; font-weight: 700; letter-spacing: -.15px; }
.xs .xs-kit-stack { display: grid; gap: 11px; }
.xs .xs-kit-example { display: grid; gap: 4px; }
.xs .xs-kit-example > span { font-size: 12px; color: var(--muted); }
.xs .xs-kit-buttons .xs-kit-example { grid-template-columns: 64px minmax(0, 1fr); align-items: center; gap: 12px; }
.xs .xs-kit-badges { display: grid; gap: 21px; }
.xs .xs-kit-badges > div {
    display: grid; grid-template-columns: 105px 1fr; align-items: center; justify-items: start;
    gap: 8px; color: var(--muted); font-size: 12px;
}
`;
