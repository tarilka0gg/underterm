/*
 * The same test as frame-oracle.c, with xterm.js as the terminal that gets
 * the frames: "frame-oracle STREAMS SEED dump" tells what has to be seen.
 *
 *   frame-oracle 1000 1 dump | node frame-xterm.mjs PACKAGES [own|6|11]
 *
 * PACKAGES is a folder with the headless package (and the unicode11 one).
 * own: xterm.js counts cells with our table, gen/width.js, as our page has
 * it. 6, 11: with a table of its own. Then a character it counts otherwise
 * may look otherwise, but nothing else may.
 */
import { createRequire } from 'module';
import { createInterface } from 'readline';
import { readdirSync, writeFileSync } from 'fs';
import { width } from '../gen/width.js';

const [dir, table = 'own'] = process.argv.slice(2);
const require = createRequire(import.meta.url);
const pkg = name => require(dir + '/' + readdirSync(dir).filter(f => f.startsWith(name)).sort()[0] + '/package');
const { Terminal } = pkg('_xterm_headless_');

const BOLD = 1, FAINT = 2, ITALIC = 4, LINE = 8, BLINK = 16, REVERSE = 32, HIDDEN = 64, STRUCK = 128;
const WIDE = 512;

/* our table as xterm.js wants one */
const own = {
	version: 'ut',
	wcwidth: width,
	charProperties(c, before) {
		let w = width(c), join = w === 0 && before !== 0;
		const old = before >> 1 & 3;
		if (c === 0xfe0f && join) /* it is only sent where it makes two cells of one */
			w = 2;
		else if (join)
			w = old;
		return w << 1 | (join ? 1 : 0);
	},
};

let t, colours;
const seen = { frames: 0, streams: 0, disputed: 0, bytes: 0, joints: 0, lost: 0, links: 0, cut: 0 };

function fail(f, what) {
	console.error(`seed ${f.seed} frame ${f.frame} (${f.cols}x${f.rows}, push ${f.push}): ${what}`);
	if (process.env.KEEP)
		writeFileSync(process.env.KEEP, Buffer.from(f.hex, 'hex'));
	process.exit(1);
}

function open(f) {
	t?.dispose();
	t = new Terminal({ allowProposedApi: true, cols: f.cols, rows: f.rows, scrollback: 100000 });
	if (table === 'own') {
		t.unicode.register(own);
		t.unicode.activeVersion = 'ut';
	} else if (table === '11') {
		t.loadAddon(new (pkg('_xterm_addon-unicode11_').Unicode11Addon)());
		t.unicode.activeVersion = '11';
	}
	colours = new Map();
	t._core._inputHandler.onColor(event => {
		for (const { type, index, color } of event) {
			const i = index === undefined ? -1 : index < 256 ? index : [258, 259, 256][index - 256];
			if (type === 1)
				colours.set(i, color.map(v => v.toString(16).padStart(2, '0')).join(''));
			else if (type === 2 && i >= 0)
				colours.delete(i);
			else if (type === 2)
				for (let k = 0; k < 256; k++)
					colours.delete(k);
		}
	});
}

/* a colour as the core has it: palette, 1 << 24 | rgb; 0 if it is the default, whose number stands in def */
function colour(rgb, palette, value, def) {
	return rgb ? value + 0x1000000 : palette ? value : def;
}

function cellof(c) {
	let text = c.getChars() || ' ';
	/* (every link is underlined with dashes for xterm.js; what we said is beneath) */
	const more = c.bg & 0x10000000 ? c.extended : { _ext: 1 << 26, underlineColor: 0, urlId: 0 };
	const line = c.fg & 0x10000000 ? more._ext >> 26 & 7 : 0;
	let mode = (c.isBold() ? BOLD : 0) | (c.isDim() ? FAINT : 0) | (c.isItalic() ? ITALIC : 0) | (line ? LINE : 0) |
		(c.isBlink() ? BLINK : 0) | (c.isInverse() ? REVERSE : 0) | (c.isInvisible() ? HIDDEN : 0) |
		(c.isStrikethrough() ? STRUCK : 0);
	let fg = colour(c.isFgRGB(), c.isFgPalette(), c.getFgColor(), 258);
	const bg = colour(c.isBgRGB(), c.isBgPalette(), c.getBgColor(), 259);
	let decor = 0;
	if (line) {
		const v = more.underlineColor, kind = v & 0x3000000;
		decor = line * 0x2000000 + (kind === 0x3000000 ? (v & 0xffffff) + 0x1000000 : kind ? v & 0xff : 0xffffff);
	}
	const link = more.urlId ? t._core._oscLinkService.getLinkData(more.urlId)?.uri ?? '' : '';
	if (c.getWidth() === 2)
		mode |= WIDE, text = text.replaceAll('\ufe0f', '');
	if (text === ' ' && !(mode & (LINE | REVERSE | STRUCK)))
		mode = 0, fg = 0;
	return [text, mode, fg, bg, decor, link];
}

/* What the core says a cell is, in the same form. */
function wanted([text, mode, fg, bg, decor, link]) {
	if (text.startsWith('picture '))
		return null; /* (their characters are compared by the core's own test) */
	return [text, mode, fg, bg, decor, link];
}

/* Whether xterm.js counts other cells for a character than we do. (Where we
 * have two cells for one that is narrow by itself, U+FE0F was sent with it.) */
function disputed([text, mode]) {
	const u = t._core.unicodeService, w = mode & WIDE ? 2 : 1;
	let sum = 0, before = 0;
	for (const ch of text) {
		const v = u.charProperties(ch.codePointAt(0), before);
		sum += (v >> 1 & 3) - (v & 1 ? before >> 1 & 3 : 0);
		before = v;
	}
	return sum !== w;
}

function row(f, what, y, line, [goeson, cells], next) {
	const c = line.getCell(0);
	for (let x = 0; x < cells.length; x++) {
		const want = wanted(cells[x]);
		if (!want || want[0] === '')
			continue;
		if (goeson === 2 && x === cells.length - 1)
			continue; /* (xterm.js gives it the looks of the wide character that did not fit) */
		const w = want[1] & WIDE ? 2 : 1;
		if (table !== 'own' && disputed(want)) {
			seen.disputed++;
			continue;
		}
		const got = cellof(line.getCell(x, c));
		/* (xterm.js notes a link's rows before it wraps: if only one character of it is
		 * in the last row, its address is forgotten together with the row above) */
		if (!x && line.isWrapped && !got[5] && want[5])
			seen.links++, want[5] = '';
		if (JSON.stringify(got) !== JSON.stringify(want)) {
			fail(f, `${what} ${y}, cell ${x}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);
		}
	}
	if (!next)
		return;
	const end = cells.at(cells.at(-1)[0] === '' ? -2 : -1);
	if (table !== 'own' && disputed(end))
		return; /* (it may wrap one character later or earlier) */
	seen.joints += !!goeson;
	/* The core has the mark on the upper row, xterm.js on the lower one: if that
	 * was the first of the screen, and erased, nothing brings the mark back. */
	if (goeson && !next.isWrapped && what === 'scrollback')
		seen.lost++;
	else if (next.isWrapped !== !!goeson)
		fail(f, `${what} ${y} goes on: ${goeson}, xterm.js: ${next.isWrapped}`);
}

for await (const text of createInterface({ input: process.stdin, crlfDelay: Infinity })) {
	const f = JSON.parse(text), b = Buffer.from(f.hex, 'hex');
	if (f.cols < 2)
		continue; /* (xterm.js has two columns at least) */
	if (f.frame === 1)
		seen.streams++;
	if (f.full)
		open(f);
	seen.frames++;
	seen.bytes += b.length;
	t._core.writeSync(b);
	const buf = t.buffer.active;
	if ((buf.type === 'alternate') !== !!f.alt)
		fail(f, `the screen is ${buf.type}`);
	if (buf.baseY !== (f.alt ? 0 : f.held))
		fail(f, `${buf.baseY} rows in the scrollback, not ${f.held}`);
	seen.cut += f.more;
	for (let y = 0; y < f.rows && !f.more; y++) /* (one that ended early has not all rows) */
		row(f, 'row', y, buf.getLine(buf.baseY + y), f.screen[y], y + 1 < f.rows && buf.getLine(buf.baseY + y + 1));
	const main = t.buffer.normal;
	f.scrollback.forEach((r, i) => {
		const y = main.baseY - 1 - i;
		if (typeof r === 'number') {
			const got = main.getLine(y).translateToString(true);
			if (r && got !== `··· ${r} row${r === 1 ? '' : 's'} not shown here ···`.slice(0, f.cols).trimEnd())
				fail(f, `${r} rows are left out, but: ${got}`);
			return;
		}
		if (f.alt && !i)
			return;
		const newer = f.scrollback[i - 1];
		row(f, 'scrollback', -1 - i, main.getLine(y), r, i && typeof newer === 'number' ? null : main.getLine(y + 1));
	});
	if (buf.cursorX !== f.x && !(f.x === f.cols - 1 && buf.cursorX === f.cols) || buf.cursorY !== f.y)
		fail(f, `cursor ${buf.cursorX},${buf.cursorY}, not ${f.x},${f.y}`);
	const core = t._core, got = {
		appcursor: t.modes.applicationCursorKeysMode, appkeypad: t.modes.applicationKeypadMode,
		paste: t.modes.bracketedPasteMode, focus: t.modes.sendFocusMode, mouse: t.modes.mouseTrackingMode,
		sgr: core.coreMouseService.activeEncoding === 'SGR', hidden: core.coreService.isCursorHidden,
	};
	for (const k in got)
		if (got[k] !== f.modes[k])
			fail(f, `mode ${k}: ${got[k]}, not ${f.modes[k]}`);
	const c = [...colours].map(([i, v]) => `${i}=${v}`).sort().join(' ');
	const want = f.colours.trim().split(' ').sort().join(' ');
	if (c !== want)
		fail(f, `colours ${c}, not ${want}`);
}
console.log(`frame-xterm (${table}): ${seen.streams} streams, ${seen.frames} frames (${seen.cut} cut), ${seen.bytes} bytes, ` +
	`${seen.disputed} cells not compared as xterm.js counts them otherwise, ` +
	`${seen.lost} of ${seen.joints} marks of lines that go on are lost, and ${seen.links} links`);
process.exit(seen.frames ? 0 : 1);
