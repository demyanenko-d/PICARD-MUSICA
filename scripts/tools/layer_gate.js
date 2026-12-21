// Ворота слоёв backend (project_docs/architecture_tz.md, раздел 3.2): кто
// кого может включать. Порты (backend/ports) - точки сборки, включают всё.
//
//   node scripts/tools/layer_gate.js        - два числа: нарушений, временных
//   node scripts/tools/layer_gate.js list   - то же с местами
//
// Нарушение - включение, которого таблица не разрешает. Временное -
// включение внутреннего заголовка плеера из host или setup: этапы 2-6 ТЗ
// убирают их, и kTempMax только убывает. Больше kTempMax - тоже нарушение.
const { execSync } = require('child_process');
const fs = require('fs');

const kTempMax = 0;

// Компонент файла по пути от backend/.
const kMedia = [/^devices\/storage\//, /^devices\/sd\/card_protocol\./, /^devices\/sd\/sd_protocol\.h$/, /^devices\/hal\/media\.h$/, /^devices\/hal\/spi\.h$/];
function component(p) {
    if (kMedia.some((r) => r.test(p))) return 'media';
    const top = p.split('/')[0];
    return { util: 'util', platform: 'platform', core: 'core', player: 'player', machine: 'host', devices: 'host', setup: 'setup', net: 'net', ports: 'ports' }[top] ?? null;
}

const kAllowed = {
    util: ['util'],
    platform: ['util', 'platform'],
    core: ['util', 'platform', 'core'],
    media: ['util', 'platform', 'media'],
    player: ['util', 'platform', 'core', 'media', 'player'],
    host: ['util', 'platform', 'core', 'media', 'player', 'host'],
    setup: ['util', 'platform', 'core', 'media', 'player', 'host', 'setup'],
    net: ['util', 'platform', 'media', 'net'],
};

// Открытые заголовки плеера (ТЗ, раздел 3.5): остальное - внутреннее.
const kPlayerOpen = [/^player\/player\.h$/, /^player\/status\.h$/, /^player\/settings\.h$/, /^player\/audio\/sound_provider\.h$/, /^player\/audio\/test_tone\.h$/, /^player\/live\/live_session\.h$/, /^player\/load\/session_loader\.h$/, /^player\/hal\//];

const list = process.argv[2] === 'list';
const files = execSync('git ls-files -co --exclude-standard backend', { encoding: 'utf8' })
    .split('\n')
    .filter((f) => /\.(cpp|h|c)$/.test(f) && !f.startsWith('backend/lib/') && fs.existsSync(f));

const bad = [], temp = [];
for (const f of files) {
    const rel = f.slice('backend/'.length);
    const from = component(rel);
    if (from === null || from === 'ports') continue;
    const lines = fs.readFileSync(f, 'utf8').replace(/\r/g, '').split('\n');
    lines.forEach((l, i) => {
        const m = l.match(/^\s*#\s*include\s+"([^"]+)"/);
        if (!m) return;
        const to = component(m[1]);
        if (to === null) return; // заголовок рядом или библиотеки
        const at = `${f}:${i + 1} -> ${m[1]}`;
        if (!kAllowed[from].includes(to)) {
            bad.push(`${from} -> ${to}: ${at}`);
        } else if (to === 'player' && from !== 'player' && !kPlayerOpen.some((r) => r.test(m[1]))) {
            temp.push(`${from} -> player (внутренний): ${at}`);
        }
    });
}
if (temp.length > kTempMax) bad.push(`временных ${temp.length} больше kTempMax ${kTempMax}`);
if (list) {
    for (const b of bad) console.log('НАРУШЕНИЕ ' + b);
    for (const t of temp) console.log('временно ' + t);
}
console.log(`${bad.length} ${temp.length}`);
process.exitCode = bad.length === 0 ? 0 : 1;
