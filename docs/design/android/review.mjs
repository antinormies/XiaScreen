// Render the Android design review. All dependencies and previews live in build/.
import { createRequire } from 'node:module';
import { readFileSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import * as ui from './screens.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const work = resolve(here, '../../../build/android-review');
const require = createRequire(join(work, 'package.json'));
const { chromium } = require('playwright-core');
const fontUrl = (path) => 'url(data:font/woff2;base64,' +
    readFileSync(join(work, 'node_modules', path)).toString('base64') + ') format("woff2")';
const faces = [400, 500, 600, 700].map(weight => {
    const url = fontUrl(`@fontsource/inter/files/inter-latin-${weight}-normal.woff2`);
    return `@font-face{font-family:Inter;src:${url};font-weight:${weight - 50} ${weight + 49};font-style:normal}`;
}).join('\n');
const mono = fontUrl('@fontsource/ibm-plex-mono/files/ibm-plex-mono-latin-500-normal.woff2');
const width = 1440;
const height = 1080;
const pdf = join(here, 'XiaScreen-Android-Review.pdf');
const phonePdf = join(here, 'XiaScreen-Android-Screens.pdf');

const topics = [
    ['setup', 'USB and Wi-Fi setup'],
    ['connection', 'Connection and recovery'],
    ['session', 'Live session'],
    ['details', 'Diagnostics and settings'],
    ['components', 'Component library'],
    ['foundations', 'Color, type and spacing'],
];
const number = n => String(n).padStart(2, '0');
const mark = ui.mark();
const arrow = '<svg width="21" height="21" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round" stroke-linecap="round"><path d="M4 12h16m-7-7 7 7-7 7"/></svg>';
const brand = () => `<a class="wordmark" href="#cover">${mark}XiaScreen<span>Android</span></a>`;
const footer = (n, note='Android companion design') => `<div class="folio">
    <span>${note}</span><a href="#cover">Contents</a><span class="mono">${number(n)} / ${number(topics.length + 1)}</span>
    </div>`;
function device(id) {
    return `<div class="device"><div class="glass" data-ui="${id}">${ui.screen(id)}</div></div>`;
}

// Thin signal traces are drawn as paths so the cover stays sharp when zoomed.
function traces() {
    const lines = Array.from({length: 39}, (_, i) => {
        const t = i / 38;
        const y = 344 + t * 475;
        const d = `M615 ${y} C${745 + 40*t} ${y}, 810 ${930 - 790*t}, 1028 ${660-290*t}
            S1300 ${220+755*t}, 1570 ${366+530*t}`;
        return `<path d="${d}" stroke-opacity="${0.26 + 0.63 * Math.sin(Math.PI * t)}"/>`;
    });
    return `<svg class="traces" width="1440" height="1080" viewBox="0 0 1440 1080" aria-hidden="true">
        <defs><linearGradient id="traceInk"><stop stop-color="#111214" stop-opacity="0"/>
        <stop offset=".25" stop-color="#65DEB7"/><stop offset=".83" stop-color="#78F4C2"/>
        <stop offset="1" stop-color="#339D7C"/></linearGradient></defs>
        <g fill="none" stroke="url(#traceInk)" stroke-width="1.2">${lines.join('')}</g>
    </svg>`;
}
function cover() {
    return `<section id="cover" class="page cover">
        ${traces()}
        <div class="cover-label mono">${mark}<span>Android design review</span></div>
        <div class="cover-title"><h1>XiaScreen</h1><p>Android companion</p></div>
        <p class="cover-deck">Set up the connection on your phone and see what reaches your PC.</p>
        <nav>${topics.map(([id, title], i) => `<a href="#${id}"><span class="mono">${number(i+2)}</span>${title}${arrow}</a>`).join('')}</nav>
        <div class="hero">${device('liveDark')}</div>
        <div class="cover-bottom mono"><span>Concept 01 &nbsp; / &nbsp; December 2026</span><span>Illustrative session data</span></div>
    </section>`;
}

const pairs = [
    {
        tag: 'Getting started', title: 'Connect to<br>your PC',
        intro: 'Both paths start with a USB data cable. Choose USB or Wi-Fi to see the steps on your phone.',
        screens: [['usb','USB cable'], ['wifi','Wi-Fi handoff']],
        notes: [
            ['USB', 'Start XiaScreen on the PC, connect the cable and approve USB debugging on the phone.'],
            ['Wi-Fi', 'On a trusted network, switch from the PC viewer. Wait for confirmation before unplugging.'],
        ],
        question: 'Is it clear which steps happen on the phone and which happen on the PC?',
        foot: 'Setup  /  Android phone and PC viewer',
    },
    {
        tag: 'Connection states', title: 'Check the<br>connection',
        intro: 'If the PC stops responding, the phone shows how to reconnect and offers a retry.',
        screens: [['checking','Checking the connection'], ['recovery','Connection lost']],
        notes: [
            ['During setup', 'Keep completed checks visible so you can see how far the connection has progressed.'],
            ['After a disconnect', 'Clear old readings. Retrying checks the PC again and keeps the selected setup method.'],
        ],
        question: 'Would you know what to check before trying again?',
        foot: 'Recovery  /  Connection checks and retry',
    },
    {
        tag: 'Session overview', title: 'Monitor a<br>live stream',
        intro: 'The frame rate stays in the same place in both themes. The chart shows how it changed over the last 12 seconds.',
        screens: [['live','Light theme'], ['liveDark','Dark theme']],
        notes: [
            ['What the rate means', 'The PC counts video frames it receives each second. A browser can still drop frames during playback.'],
            ['When to show Live', 'Wait for incoming media. If readings stop, show the connection state and clear stale numbers.'],
        ],
        question: 'Which readings do you need on the main screen while streaming?',
        foot: 'Illustrative readings  /  Incoming video at the PC',
    },
    {
        tag: 'Secondary controls', title: 'Inspect and<br>customize',
        intro: 'Check the session totals without leaving the live screen. Open Settings to change the theme or revisit setup.',
        screens: [['diagnostics','Session diagnostics'], ['settings','Settings']],
        notes: [
            ['Diagnostics', 'Tap Done, swipe the sheet down or use Android Back. The stream continues.'],
            ['Appearance', 'Follow the system theme by default. A manual choice applies throughout the companion and persists on restart.'],
        ],
        question: 'Is any detail in the sheet important enough to move to the live screen?',
        foot: 'Illustrative readings  /  Diagnostics and appearance',
    },
];
function pair(p, index) {
    const id = topics[index][0];
    const notes = p.notes.map(([name, copy], j) => `<div class="point">
        <span class="index mono">${number(2*index+j+1)}</span><div><h3>${name}</h3><p>${copy}</p></div>
    </div>`).join('');
    const views = p.screens.map(([key, label], j) => `<div class="mock">
        <div class="mock-cap"><span class="mono">${number(index*2+j+1)}</span>${label}</div>${device(key)}
    </div>`).join('');
    return `<section id="${id}" class="page pair">
        ${brand()}
        <div class="copy">
            <span class="eyebrow mono">${p.tag}</span>
            <h2>${p.title}</h2>
            <p class="intro">${p.intro}</p>
            <div class="points">${notes}</div>
        </div>
        <aside><div class="mono">For review</div><p>${p.question}</p></aside>
        <div class="mock-pair">${views}</div>
        ${footer(index+2,p.foot)}
    </section>`;
}
function kitPage() {
    return `<section class="page specimens" id="components">
        ${brand()}<span class="chapter mono">Design system &nbsp; / &nbsp; 01</span>
        <header class="heading"><h2>Component library</h2><p>Shared controls for the Android companion, using shadcn’s visual language and Android touch targets.</p></header>
        <div class="kit" data-ui="kit">${ui.kit()}</div>
        ${footer(6,'Component specimens  /  Android only')}
    </section>`;
}

const colors = [
    ['Background', '#FAFAFA', '#101012'],
    ['Surface', '#FFFFFF', '#18181B'],
    ['Text', '#18181B', '#FAFAFA'],
    ['Border', '#E4E4E7', '#303036'],
    ['Live', '#047857', '#6EE7B7'],
    ['Recovery', '#92400E', '#F8BD76'],
];
const typeRows = [
    ['Screen title', 'Streaming', 24, 700],
    ['Body', 'Connect your phone', 16, 400],
    ['Button', 'Check connection', 14, 600],
];
function foundations() {
    const palette = colors.map(([role, light, dark]) =>
        `<div class="color-row"><b>${role}</b>${[light,dark].map(c =>
            `<span class="mono"><i style="background:${c}"></i>${c}</span>`).join('')}</div>`).join('');
    const type = typeRows.map(([name, value, size, weight]) =>
        `<div class="type-row"><b>${name}</b><span style="font-size:${size}px;font-weight:${weight}">${value}</span><span class="mono">${size} sp</span></div>`).join('');
    return `<section class="page foundations" id="foundations">
        ${brand()}<span class="chapter mono">Design system &nbsp; / &nbsp; 02</span>
        <header class="heading"><h2>Android foundations</h2><p>Use the same color roles in both themes. Pair every status color with a label or an icon.</p></header>
        <div class="spec-columns">
            <div>
                <h3>Theme colors</h3>
                <div class="color-row mono labels"><span>Role</span><span>Light</span><span>Dark</span></div>
                ${palette}
                <p class="guide">Primary buttons reverse the theme’s contrast. Reserve green for positive states and amber for recovery.</p>
            </div>
            <div>
                <h3>Type scale</h3>
                <div class="type-rows">${type}</div>
                <p class="guide">Let text grow with Android font size. At large sizes, stack labels above values and allow content to scroll.</p>
                <h3 class="spacing-title">Spacing and touch</h3>
                <div class="measures">
                    <div class="touch-icon"><svg width="23" height="23" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><path d="m6 6 12 12M6 18 18 6"/></svg></div>
                    <span><strong>48 dp minimum</strong>Touch target for every action</span>
                    <div class="spacing-icon"></div>
                    <span><strong>16 dp gutters</strong>4 dp spacing grid</span>
                </div>
                <div class="measures">
                    <div class="radius-icon btn"></div>
                    <span><strong>8 dp radius</strong>Controls</span>
                    <div class="radius-icon card"></div>
                    <span><strong>12 dp radius</strong>Cards with a 1 dp border</span>
                </div>
            </div>
        </div>
        <div class="a11y"><span class="mono">TalkBack</span>Announce connection changes once. Read the latest frame rate when the user focuses the metric.</div>
        ${footer(7,'Proposed design tokens  /  Jetpack Compose')}
    </section>`;
}

const styles = `
${faces}
@font-face{font-family:Plex;src:${mono};font-weight:500;font-style:normal}
@page{size:${width}px ${height}px;margin:0}
*{box-sizing:border-box}
body{margin:0;font-family:Inter,sans-serif;-webkit-print-color-adjust:exact;print-color-adjust:exact}
:root{--ink:#17171b;--muted:#535359;--sub:#5e6165;--paper:#f5f6f5;--line:#d1d5d3;--green:#047857}
a{color:inherit;text-decoration:none}
.page{height:${height}px;width:${width}px;position:relative;overflow:hidden;break-after:page;background:var(--paper);color:var(--ink);isolation:isolate}
.page:last-child{break-after:auto}
.page :where(h1,h2,h3,p){margin:0}
.mono{font:500 15px/1.4 Plex,monospace;letter-spacing:.025em;font-variant-numeric:tabular-nums}
.wordmark,.cover-label{position:absolute;left:64px;top:47px;display:flex;align-items:center;gap:11px;line-height:34px}
.wordmark{font-size:22px;letter-spacing:-.9px;font-weight:690}
.wordmark>span{color:var(--sub);font-weight:440;letter-spacing:-.4px;padding-left:16px;margin-left:6px;border-left:1px solid #c6caca;font-size:18px;line-height:20px}
.wordmark>svg,.cover-label>svg{width:32px;height:32px;display:block}
.folio{position:absolute;left:64px;bottom:0;height:72px;right:64px;display:flex;align-items:center;justify-content:space-between;border-top:1px solid var(--line);font-size:16px;color:var(--muted)}
.folio>a{margin-left:auto;margin-right:45px;color:#29292e;text-decoration:underline;text-underline-offset:4px}
.folio>.mono{color:var(--ink)}
.cover{background:#111214;color:white}
.traces{position:absolute;inset:0;z-index:-1}
.cover-label,.cover-bottom{text-transform:uppercase;letter-spacing:.085em}
.cover-label{color:#94efc4;gap:17px;top:65px;left:80px}
.cover-label>svg{width:40px;height:40px}
.cover-title{position:absolute;left:76px;top:195px}
.cover-title h1{font-weight:665;line-height:1.03;font-size:114px;letter-spacing:-.065em}
.cover-title p{margin-top:9px;margin-left:4px;color:#d8d9dd;font-size:51px;line-height:1.16;letter-spacing:-.051em;font-weight:400}
.cover-deck{position:absolute;top:436px;left:82px;width:520px;font-size:26px;line-height:1.42;font-weight:415;letter-spacing:-.026em;color:#d1d2d5}
.cover nav{position:absolute;left:82px;top:590px;width:507px}
.cover nav>a{display:flex;height:56px;align-items:center;gap:24px;font-size:20px;letter-spacing:-.018em;border-top:1px solid #3b3c40}
.cover nav>a:last-child{border-bottom:1px solid #3b3c40}
.cover nav .mono{color:#90e6c6;font-size:15px}
.cover nav svg{margin-left:auto;color:#bdbec1}
.cover-bottom{position:absolute;bottom:43px;left:82px;right:80px;color:#b9bbbe;display:flex;justify-content:space-between;font-size:14px}
.device{width:406px;height:860px;border-radius:44px;background:#141416;box-shadow:0 0 0 1px #08090c,0 0 0 2px #75777b,0 13px 26px -17px #15171b66;padding:8px;position:relative}
.glass{width:390px;height:844px;border-radius:36px;overflow:hidden;position:relative}
.device::before{content:'';width:3px;border-radius:0 2px 2px 0;height:56px;background:#484a4c;position:absolute;top:162px;right:-4px;box-shadow:0 102px 0 #484a4c,0 140px 0 #484a4c}
.hero{position:absolute;top:89px;right:196px}
.hero>.device{box-shadow:0 0 0 1px #97979b,0 0 0 3px #3e3e42,0 0 0 4px #85858b,0 30px 60px #040406aa;background:#08080a}
.mock-pair{position:absolute;top:48px;right:64px;display:flex;gap:56px}
.mock-cap{display:flex;align-items:center;justify-content:center;gap:12px;height:32px;font-size:19px;letter-spacing:-.025em;font-weight:575;margin-bottom:34px}
.mock-cap .mono{font-size:14px;color:var(--green);font-weight:500;border-right:1px solid #c9cdc9;line-height:17px;padding-right:12px}
.copy{position:absolute;top:158px;left:64px;width:366px}
.eyebrow,.pair aside .mono,.chapter,.labels,.a11y .mono{font-size:15px;color:var(--green);text-transform:uppercase;letter-spacing:.065em}
.copy h2,.heading h2{font-size:60px;line-height:1.04;font-weight:635;letter-spacing:-.052em;text-wrap:balance}
.copy h2{margin-top:21px}
.copy .intro{font-size:22px;line-height:1.43;color:#33343a;letter-spacing:-.023em;margin-top:27px}
.points{margin-top:39px;display:grid;gap:26px}
.point{display:grid;grid-template-columns:41px 1fr}
.point .index{color:var(--green);line-height:26px}
.point h3{font-size:20px;font-weight:635;letter-spacing:-.025em;line-height:1.3}
.point p{margin-top:6px;color:var(--muted);font-size:18px;letter-spacing:-.016em;line-height:1.42}
.pair aside{position:absolute;left:64px;width:366px;bottom:122px;padding-top:21px;border-top:1px solid var(--line)}
.pair aside p{font-size:20px;letter-spacing:-.015em;line-height:1.38;margin-top:10px;font-weight:480}
#session{--paper:#edf5f0;--line:#c5d8ce}
.chapter{position:absolute;top:54px;right:64px}
.heading{position:absolute;top:128px;left:64px;right:64px;display:flex;align-items:center;justify-content:space-between}
.heading h2{font-size:55px}
.heading p{font-size:20px;letter-spacing:-.021em;line-height:1.38;width:526px;color:var(--muted)}
.specimens,.foundations{background:#fff}
.kit{position:absolute;left:170px;top:256px;width:1100px;height:670px;transform:scale(1.08);transform-origin:50% 50%}
.spec-columns{position:absolute;top:249px;left:64px;right:64px;display:grid;grid-template-columns:1fr 1fr;gap:80px}
.spec-columns h3{border-top:1.5px solid #222;padding-top:23px;font-size:27px;letter-spacing:-.035em;font-weight:625}
.color-row,.type-row{display:grid;align-items:center;border-bottom:1px solid #dcdfe1}
.color-row{grid-template-columns:1.1fr 1fr 1fr;height:62px}
.color-row .mono{display:flex;align-items:center;gap:13px;font-size:16px;letter-spacing:0}
.color-row i{width:45px;height:42px;border-radius:7px;border:1px solid #1616161f}
.color-row b,.type-row b{font-weight:550;font-size:18px;letter-spacing:-.02em}
.labels{height:57px;padding-top:11px;font-size:14px;color:var(--sub)}
.guide{font-size:19px;line-height:1.5;letter-spacing:-.016em;color:var(--muted);margin:26px 0 0;max-width:577px}
.type-rows{margin-top:18px}
.type-row{grid-template-columns:142px auto 70px;height:53px}
.type-row .mono{color:var(--muted);text-align:right}
.spec-columns .spacing-title{margin-top:28px}
.measures{display:grid;grid-template-columns:52px 1fr 52px 1fr;align-items:center;column-gap:16px;margin-top:30px}
.measures>span{font-size:16px;color:var(--muted);letter-spacing:-.015em;line-height:1.5}
.measures strong{display:block;color:var(--ink);font-size:18px;font-weight:585}
.touch-icon,.spacing-icon,.radius-icon{width:48px;height:48px}
.touch-icon{display:grid;place-items:center;color:var(--green);border:1px dashed var(--green);background:#effaf4;border-radius:5px}
.spacing-icon{background:#bef0d9;border:solid var(--ink);border-width:0 16px}
.radius-icon.btn{background:var(--ink);border-radius:8px}
.radius-icon.card{background:#fafafa;border:1px solid #94949c;border-radius:12px}
.a11y{position:absolute;bottom:116px;left:64px;right:64px;display:flex;gap:26px;align-items:center;color:#163d31;background:#edf6f1;font-size:19px;letter-spacing:-.016em;padding:23px}
@media screen{body{background:#ddd}.page{margin:0 auto 20px}}
`;

const content = cover() + pairs.map(pair).join('') + kitPage() + foundations();
const html = `<!doctype html><html lang="en"><head><meta charset="UTF-8">
<title>XiaScreen — Android companion design review</title><style>${styles}\n${ui.css}</style></head><body>${content}</body></html>`;
const preview = join(work,'review.html');
writeFileSync(preview, html);
const browser = await chromium.launch({ executablePath: process.env.CHROME_BIN || '/usr/bin/google-chrome-stable', headless:true });
try {
    const page = await browser.newPage({ viewport:{width, height}, deviceScaleFactor:1 });
    await page.emulateMedia({media:'print'});
    await page.goto(pathToFileURL(preview).href);
    await page.evaluate(async () => {await document.fonts.ready});
    const problems = await page.evaluate(() => {
        const problems=[];
        for(const section of document.querySelectorAll('.page')) {
            const label=section.id;
            const bounds=section.getBoundingClientRect();
            const copy=section.querySelector('.copy');
            if (copy && copy.getBoundingClientRect().bottom > section.querySelector('aside').getBoundingClientRect().top-13)
                problems.push([label,'copy touches review question']);
            for(const box of section.querySelectorAll('[data-ui]')) {
                const frame=box.getBoundingClientRect();
                const expected=box.dataset.ui==='kit'?[1100,670]:[390,844];
                const ui=box.firstElementChild;
                if(ui.offsetWidth!==expected[0] || ui.offsetHeight!==expected[1])
                    problems.push([label,box.dataset.ui,'size',ui.offsetWidth,ui.offsetHeight]);
                for(const button of ui.querySelectorAll('button')) {
                    if(button.offsetWidth < 48 || button.offsetHeight < 48)
                        problems.push([label,box.dataset.ui,'small tap target',button.textContent.trim()]);
                }
                for(const el of ui.querySelectorAll('section, main, button, h1, h2, h3, p, li, dl')) {
                    if(el.scrollWidth > el.clientWidth + 1 || el.scrollHeight > el.clientHeight + 1)
                        problems.push([label,box.dataset.ui,'overflow',el.className]);
                }
                const walker=document.createTreeWalker(box,NodeFilter.SHOW_TEXT);
                while(walker.nextNode()) {
                    const txt=walker.currentNode;
                    if(!txt.textContent.trim() || txt.parentElement.closest('svg,style'))continue;
                    const range=document.createRange();
                    range.selectNodeContents(txt);
                    for(const r of range.getClientRects()) {
                        if(r.left<frame.left-1||r.right>frame.right+1||r.top<frame.top-1||r.bottom>frame.bottom+1)
                            problems.push([label,box.dataset.ui,txt.textContent.trim().slice(0,36),'text outside bounds']);
                    }
                }
            }
            for(const el of section.querySelectorAll('.copy,aside,.mock-pair,.hero,.kit,.heading,.a11y,.spec-columns')) {
                const r=el.getBoundingClientRect();
                if(r.right>bounds.right+1||r.bottom>bounds.bottom+1||r.left<bounds.left-1||r.top<bounds.top-1)
                    problems.push([label,el.className,'outside page']);
            }
        }
        return problems;
    });
    if(problems.length) throw new Error('Review layout ' + JSON.stringify(problems));
    await page.pdf({path:pdf, preferCSSPageSize:true, printBackground:true, tagged:true, outline:true});
    console.log(`Exported ${await page.locator('.page').count()} pages to ${pdf}`);

    // A separate portrait export keeps the mockups legible on Android PDF viewers.
    const screens = pairs.flatMap(pair => pair.screens).map(([id]) => ui.screen(id));
    await page.setViewportSize({width:390,height:844});
    await page.setContent(`<!doctype html><html lang="en"><head><meta charset="utf-8">
        <title>XiaScreen — Android screen concepts with sample data</title>
        <style>${faces}\n${ui.css}
        /* Leave room for paint beyond the 390px screen when Chromium rounds the media box. */
        @page{size:391px 844px;margin:0}
        body{margin:0}
        .xs.xs-phone{box-shadow:1px 1px 0 1px var(--bg)}
        .xs-phone:not(:last-child){break-after:page}
        </style></head><body>${screens.join('')}</body></html>`);
    await page.evaluate(async () => {await document.fonts.ready});
    await page.pdf({path:phonePdf, preferCSSPageSize:true, printBackground:true, tagged:true, outline:true});
    console.log(`Exported ${screens.length} screens to ${phonePdf}`);
} finally {
    await browser.close();
}
