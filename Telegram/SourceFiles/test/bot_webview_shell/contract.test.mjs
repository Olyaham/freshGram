import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';

import {
	readShellFile,
	repositoryRoot,
} from './shell_fixture.mjs';

const body = readShellFile('body.html');
const css = readShellFile('page.css');
const js = readShellFile('page.js');
const nativeSource = fs.readFileSync(path.join(
	repositoryRoot,
	'Telegram/SourceFiles/ui/chat/attach/attach_bot_webview.cpp'), 'utf8');
const linuxShellSource = fs.readFileSync(path.join(
	repositoryRoot,
	'Telegram/SourceFiles/ui/chat/attach/attach_bot_webview_linux_shell.cpp'), 'utf8');
const stylesSource = fs.readFileSync(path.join(
	repositoryRoot,
	'Telegram/SourceFiles/payments/ui/payments.style'), 'utf8');
const qrcSource = fs.readFileSync(path.join(
	repositoryRoot,
	'Telegram/Resources/qrc/telegram/bot_webview_shell.qrc'), 'utf8');

function all(source, pattern) {
	return Array.from(source.matchAll(pattern), (match) => match[1]);
}

function unique(values) {
	return Array.from(new Set(values));
}

const htmlIds = unique(all(body, /\bid="([^"]+)"/g));
const jsIds = unique(all(js, /getElementById\('([^']+)'\)/g));

test('body.html provides every element page.js asks for', () => {
	const missing = jsIds.filter((id) => !htmlIds.includes(id));
	assert.deepEqual(missing, []);
});

test('body.html ids are unique', () => {
	const ids = all(body, /\bid="([^"]+)"/g);
	const duplicates = ids.filter((id, index) => ids.indexOf(id) !== index);
	assert.deepEqual(unique(duplicates), []);
});

test('page.js does not look up retired elements', () => {
	assert.ok(!js.includes('pointer-shield'));
	assert.ok(!body.includes('pointer-shield'));
	assert.ok(!css.includes('pointer-shield'));
});

test('every id selector in page.css exists in body.html', () => {
	const selectors = unique(all(css, /#([A-Za-z][\w-]*)/g));
	const knownIds = new Set(htmlIds);
	const missing = selectors.filter((id) => {
		const looksLikeColor = /^[0-9a-f]+$/i.test(id) && id.length <= 8;
		return !looksLikeColor && !knownIds.has(id);
	});
	assert.deepEqual(missing, []);
});

test('freshGram shell chrome is part of the DOM contract', () => {
	for (const id of ['disclosure', 'menu-backdrop', 'blocker', 'loading']) {
		assert.match(body, new RegExp(`id="${id}"`));
	}
	assert.match(css, /#disclosure\s*\{/);
	assert.match(css, /#disclosure\.visible\s*\{/);
	assert.match(css, /#menu-backdrop\.visible/);
	assert.match(css, /#menu-backdrop\.held/);
	assert.match(css, /#blocker\s*\{/);
	assert.match(css, /#root\.blocked #blocker\s*\{/);
	assert.match(css, /#loading\s*\{/);
	assert.match(css, /#root\.loading #loading\s*\{/);
});

test('the blocker sits above the menu and its backdrop', () => {
	const zIndexOf = (selector) => {
		const block = css.match(
			new RegExp(`${selector.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}\\s*\\{([^}]*)\\}`));
		assert.ok(block, `missing ${selector} rule`);
		const zIndex = block[1].match(/z-index:\s*(\d+)/);
		assert.ok(zIndex, `missing z-index in ${selector}`);
		return Number(zIndex[1]);
	};
	assert.ok(zIndexOf('#blocker') > zIndexOf('#menu'));
	assert.ok(zIndexOf('#blocker') > zIndexOf('#menu-backdrop'));
});

test('the footer gap keeps disclosure and button spacing in sync', () => {
	assert.match(css, /--disclosure-skip:/);
	assert.match(css, /--footer-button-skip:/);
	assert.match(css, /--footer-gap:\s*var\(--disclosure-skip\)/);
	assert.match(css, /#body\s*\{[^}]*gap:\s*var\(--footer-gap\)/s);
	assert.match(css, /#root\.fullscreen #body\s*\{[^}]*gap:\s*0/s);
	assert.match(css, /#root\.fullscreen #menu\s*\{[^}]*- 8px/s);
});

test('page.js reports every metric the native side sends', () => {
	const metricsBlock = linuxShellSource.match(
		/QJsonObject Metrics\(\) \{([\s\S]*?)\n\}/);
	assert.ok(metricsBlock, 'LinuxShell::Metrics not found');
	const nativeMetrics = unique(
		all(metricsBlock[1], /u"(\w+)"_q/g));
	const jsMetrics = unique(
		all(js, /setMetric\('--[a-z-]+', data\.(\w+)\)/g));
	const missing = jsMetrics.filter((metric) => !nativeMetrics.includes(metric));
	assert.deepEqual(missing, []);
	for (const metric of ['disclosureSkip', 'footerButtonSkip']) {
		assert.ok(nativeMetrics.includes(metric));
		assert.match(stylesSource, new RegExp(`botWebViewShell${
			metric === 'disclosureSkip' ? 'DisclosureSkip' : 'FooterButtonSkip'}:`));
	}
});

test('the shell keeps the FreshGram move/resize protocol', () => {
	assert.match(js, /shell_begin_move/);
	assert.match(js, /shell_begin_resize/);
	assert.ok(!js.includes('shell_set_drag_regions'));
	assert.match(js, /data-resize-edge/);
	assert.equal((css.match(/\.resize-handle\[data-resize-edge=/g) || []).length, 8);
});

test('native chrome methods match the page.js API', () => {
	for (const method of [
		'bootstrap',
		'setTitle',
		'setChrome',
		'setColors',
		'setAssets',
		'setMenu',
		'setButton',
		'setButtonIcon',
		'setBlocked',
		'setProgress',
		'reloadFrame',
		'sendViewport',
	]) {
		assert.match(js, new RegExp(`${method}: function`));
		assert.match(nativeSource, new RegExp(`"${method}"`));
	}
	assert.match(js, /shell_close_layer/);
	assert.match(nativeSource, /shell_close_layer/);
});

test('the packaged shell resources match the tested files', () => {
	for (const name of ['page.css', 'page.js', 'body.html']) {
		assert.match(qrcSource, new RegExp(`<file alias="${name}">`));
	}
	assert.equal(
		(js.match(/TDESKTOP_SHELL_TOKEN_PLACEHOLDER/g) || []).length,
		1);
	assert.match(linuxShellSource, /TDESKTOP_SHELL_TOKEN_PLACEHOLDER/);
});

test('upstream shell fixes are present in page.js', () => {
	assert.match(js, /document\.addEventListener\('contextmenu', function\(event\) \{\s*event\.preventDefault\(\);/);
	assert.match(js, /window\.addEventListener\('blur', closeMenu\)/);
	assert.match(js, /menuBackdrop\.classList\.add\('held'\)/);
	assert.match(js, /button\.classList\.add\('pressed'\)/);
});

test('page.js refuses untrusted shell actions', () => {
	assert.match(js, /event\.isTrusted/);
	assert.match(js, /function beginShellControl\(command, event, extra\) \{[\s\S]*?!event\.isTrusted/s);
	assert.match(js, /function toggleMenu\(event\) \{[\s\S]*?!event\.isTrusted/s);
});
