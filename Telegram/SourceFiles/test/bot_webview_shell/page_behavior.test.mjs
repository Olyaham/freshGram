import test from 'node:test';
import assert from 'node:assert/strict';

import {
	findAll,
	loadShell,
	shellEvents,
	webAppEvents,
} from './shell_fixture.mjs';

const token = 'test-shell-token';

function bootstrapData(overrides = {}) {
	return {
		title: 'Mini App',
		url: 'https://example.com/app',
		sameOrigin: false,
		backVisible: false,
		menuVisible: true,
		badgeVisible: false,
		metrics: {
			shellRadius: 7,
			shellPaddingTop: 12,
			shellPaddingRight: 12,
			shellPaddingBottom: 12,
			shellPaddingLeft: 12,
			shadowPaddingTop: 12,
			shadowPaddingRight: 14,
			shadowPaddingBottom: 16,
			shadowPaddingLeft: 14,
			headerHeight: 60,
			titlePaddingTop: 0,
			titlePaddingRight: 0,
			titlePaddingBottom: 0,
			titlePaddingLeft: 0,
			badgeSkip: 4,
			frameRadius: 6,
			controlWidth: 36,
			controlHeight: 36,
			buttonHeight: 40,
			buttonGapX: 12,
			buttonGapY: 8,
			disclosureSkip: 13,
			footerButtonSkip: 11,
			fullscreenControlWidth: 44,
			fullscreenControlHeight: 44,
			fullscreenControlTop: 8,
			fullscreenControlRight: 8,
			fullscreenControlGap: 8,
		},
		colors: {
			bodyBg: '#ffffff',
			titleBg: '#000000',
			bottomBg: '#f0f0f0',
		},
		assets: {},
		...overrides,
	};
}

function setup(options = {}) {
	const shell = loadShell(options);
	return shell;
}

function boot(overrides = {}, options = {}) {
	const shell = setup(options);
	shell.api.bootstrap(bootstrapData(overrides), shell.token);
	return shell;
}

function frameOf(shell) {
	return shell.element('frame-wrap').children[0];
}

function loadFrame(shell) {
	const frame = frameOf(shell);
	assert.ok(frame, 'shell created no iframe');
	shell.fire(frame, 'load');
	return frame;
}

function posted(shell) {
	return shell.posted.map((entry) => ({
		origin: entry.origin,
		message: JSON.parse(entry.message),
	}));
}

function lastShellEvent(shell) {
	return shellEvents(shell.calls).at(-1);
}

function textOf(element) {
	return element.textContent;
}

function rootVar(shell, name) {
	return shell.element('root').style.getPropertyValue(name);
}

test('bootstrap is token-gated and installs the sandboxed frame', () => {
	const shell = setup();
	shell.api.bootstrap(bootstrapData(), 'wrong-token');
	assert.equal(shell.element('title').textContent, '');
	assert.equal(frameOf(shell), undefined);

	shell.api.bootstrap(bootstrapData(), shell.token);
	assert.equal(shell.element('title').textContent, 'Mini App');
	assert.equal(shell.document.title, 'Mini App');
	const frame = loadFrame(shell);
	assert.equal(frame.src, 'https://example.com/app');
	assert.match(frame.getAttribute('sandbox'), /allow-scripts/);
	assert.match(frame.getAttribute('sandbox'), /allow-same-origin/);
	assert.equal(
		frame.getAttribute('allow'),
		'clipboard-read; clipboard-write; fullscreen');
	assert.equal(frame.referrerPolicy, 'no-referrer');
	assert.equal(frame.parentNode, shell.element('frame-wrap'));
});

test('every shell method rejects a foreign token', () => {
	const shell = boot();
	const before = {
		title: shell.element('title').textContent,
		root: shell.element('root').className,
		menu: shell.element('menu').className,
	};
	shell.api.setTitle({ title: 'Hacked' }, 'foreign');
	shell.api.setChrome({ backVisible: true }, 'foreign');
	shell.api.setColors({ bodyBg: '#000000' }, 'foreign');
	shell.api.setAssets({ verifiedBadge: { url: 'https://x/b.png' } }, 'foreign');
	shell.api.setMenu({ items: [{ id: 'x', text: 'X' }] }, 'foreign');
	shell.api.setButton({ name: 'main', visible: true }, 'foreign');
	shell.api.setBlocked({ blocked: true }, 'foreign');
	shell.api.setProgress({ shown: true }, 'foreign');
	shell.api.reloadFrame({}, 'foreign');
	shell.api.sendViewport({}, 'foreign');
	shell.api.nativeEvent('fullscreen_changed', { is_fullscreen: true }, 'foreign');
	assert.equal(shell.element('title').textContent, before.title);
	assert.equal(shell.element('root').className, before.root);
	assert.equal(shell.element('menu').className, before.menu);
	assert.equal(shellEvents(shell.calls).length, 0);
});

test('metrics and colors reach the CSS variables', () => {
	const shell = boot();
	assert.equal(rootVar(shell, '--header-height'), '60px');
	assert.equal(rootVar(shell, '--disclosure-skip'), '13px');
	assert.equal(rootVar(shell, '--footer-button-skip'), '11px');

	const metrics = {
		headerHeight: 72.5,
		disclosureSkip: 15,
		footerButtonSkip: NaN,
		shellRadius: 'wide',
	};
	shell.api.bootstrap(bootstrapData({ metrics }), shell.token);
	assert.equal(rootVar(shell, '--header-height'), '72.5px');
	assert.equal(rootVar(shell, '--disclosure-skip'), '15px');
	assert.equal(rootVar(shell, '--footer-button-skip'), '11px');
	assert.equal(rootVar(shell, '--shell-radius'), '7px');
});

test('colors derive readable title and footer contrast', () => {
	const shell = boot();
	assert.equal(rootVar(shell, '--body-bg'), '#ffffff');
	assert.equal(rootVar(shell, '--title-bg'), '#000000');
	assert.equal(rootVar(shell, '--title-fg'), '#ffffff');
	assert.equal(rootVar(shell, '--bottom-bg'), '#f0f0f0');
	assert.equal(rootVar(shell, '--footer-fg'), 'rgba(0, 0, 0, 0.64)');
	assert.equal(rootVar(shell, '--title-control-fg'), 'rgba(255, 255, 255, 0.6)');
	assert.equal(rootVar(shell, '--title-control-ripple'), 'rgba(255, 255, 255, 0.06)');

	shell.api.setColors({
		bodyBg: '#000000',
		titleBg: '#ffffff',
		bottomBg: '#111111',
	}, shell.token);
	assert.equal(rootVar(shell, '--footer-fg'), 'rgba(255, 255, 255, 0.6)');
	assert.equal(rootVar(shell, '--title-fg'), '#000000');
	assert.equal(rootVar(shell, '--title-control-fg'), 'rgba(0, 0, 0, 0.64)');
	assert.equal(rootVar(shell, '--bottom-bg'), '#111111');

	shell.api.setColors({ bodyBg: 'red', titleBg: '#12345' }, shell.token);
	assert.equal(rootVar(shell, '--body-bg'), 'red');
	assert.equal(rootVar(shell, '--title-bg'), '#12345');
	assert.equal(rootVar(shell, '--footer-fg'), 'rgba(255, 255, 255, 0.6)');
	assert.equal(rootVar(shell, '--title-fg'), '#000000');
});

test('chrome toggles controls and the verified badge', () => {
	const shell = boot();
	const back = shell.element('back');
	const menu = shell.element('menu-toggle');
	const badge = shell.element('badge');
	assert.ok(back.classList.contains('hidden'));
	assert.ok(!menu.classList.contains('hidden'));
	assert.ok(badge.classList.contains('hidden'));
	assert.equal(menu.disabled, true);

	shell.api.setChrome({ backVisible: true, menuVisible: true }, shell.token);
	assert.ok(!back.classList.contains('hidden'));
	shell.api.setMenu({ items: [{ id: 'a', text: 'A' }] }, shell.token);
	assert.equal(menu.disabled, false);

	shell.api.setChrome({ badgeVisible: true }, shell.token);
	assert.ok(badge.classList.contains('hidden'));
	shell.api.setAssets({
		verifiedBadge: {
			url: 'https://example.com/badge.png',
			width: 18,
			height: 18,
			alt: 'Verified',
		},
	}, shell.token);
	assert.ok(!badge.classList.contains('hidden'));
	assert.equal(badge.getAttribute('aria-hidden'), 'false');
	assert.equal(badge.getAttribute('aria-label'), 'Verified');
	assert.equal(badge.style.backgroundImage, 'url(https://example.com/badge.png)');

	shell.api.setChrome({ menuVisible: false }, shell.token);
	assert.ok(menu.classList.contains('hidden'));
	assert.equal(menu.disabled, true);
});

test('menu opens, renders groups and closes from every dismiss path', () => {
	const shell = boot();
	const menu = shell.element('menu');
	const backdrop = shell.element('menu-backdrop');
	const toggle = shell.element('menu-toggle');
	shell.api.setMenu({
		items: [
			{ id: 'first', text: 'First', subtitle: 'Subtitle', icon: 'star' },
			{ separator: true },
			{
				id: 'group',
				text: 'Group',
				children: [
					{ id: 'child', text: 'Child', actionLabel: '1 MB' },
				],
			},
		],
	}, shell.token);
	shell.api.setAssets({
		icons: { star: { url: 'https://example.com/star.png' } },
	}, shell.token);
	assert.equal(shell.element('menu-list').children.length, 3);

	const openMenu = () => shell.fire(toggle, 'click');
	openMenu();
	assert.equal(lastShellEvent(shell).eventType, 'shell_menu_request');
	assert.equal(shellEvents(shell.calls).length, 1);
	assert.ok(menu.classList.contains('visible'));
	assert.ok(backdrop.classList.contains('visible'));
	assert.ok(toggle.classList.contains('active'));
	assert.equal(toggle.rippleHeld, true);
	const first = findAll(menu, 'menu-item')[0];
	assert.match(textOf(first), /First/);
	assert.match(textOf(first), /Subtitle/);
	assert.match(textOf(first).length > 0 ? first.querySelectorAll('.menu-item-icon')[0].style.backgroundImage : '', /star\.png/);

	shell.fire(first, 'click');
	assert.equal(lastShellEvent(shell).eventType, 'shell_menu_action');
	assert.deepEqual(lastShellEvent(shell).eventData, { id: 'first' });
	assert.ok(!menu.classList.contains('visible'));
	assert.ok(!backdrop.classList.contains('visible'));
	assert.equal(toggle.rippleHeld, false);

	openMenu();
	shell.fire(shell.document, 'mousedown', { target: shell.element('root') });
	assert.ok(!menu.classList.contains('visible'));

	openMenu();
	shell.fire(backdrop, 'mousedown');
	assert.ok(!menu.classList.contains('visible'));

	openMenu();
	shell.fire(shell.window, 'keydown', { key: 'Escape' });
	assert.ok(!menu.classList.contains('visible'));

	openMenu();
	shell.fire(shell.window, 'blur');
	assert.ok(!menu.classList.contains('visible'));
	assert.ok(!backdrop.classList.contains('visible'));

	const callsBeforeUntrusted = shellEvents(shell.calls).length;
	shell.fire(toggle, 'click', { isTrusted: false });
	assert.ok(!menu.classList.contains('visible'));
	assert.equal(shellEvents(shell.calls).length, callsBeforeUntrusted);
});

test('groups and child actions are rendered with their labels', () => {
	const shell = boot();
	shell.api.setMenu({
		items: [
			{
				text: 'Group',
				children: [
					{ id: 'child', text: 'Child', actionLabel: '1 MB' },
					{ separator: true },
				],
			},
		],
	}, shell.token);
	const list = shell.element('menu-list');
	assert.equal(list.children.length, 1);
	const group = list.children[0];
	assert.ok(group.classList.contains('menu-group'));
	const children = group.querySelectorAll('.menu-group-children')[0];
	assert.equal(children.children.length, 2);
	const row = children.children[0];
	assert.ok(row.classList.contains('menu-download'));
	assert.match(textOf(row), /Child/);
	assert.match(textOf(row), /1 MB/);
	assert.ok(children.children[1].classList.contains('menu-separator'));
});

test('blocked state closes the menu and routes blocker clicks to native', () => {
	const shell = boot();
	const menu = shell.element('menu');
	const toggle = shell.element('menu-toggle');
	const blocker = shell.element('blocker');
	shell.api.setMenu({ items: [{ id: 'a', text: 'A' }] }, shell.token);
	shell.fire(toggle, 'click');
	assert.ok(menu.classList.contains('visible'));

	shell.api.setBlocked({ blocked: true }, shell.token);
	assert.ok(shell.element('root').classList.contains('blocked'));
	assert.ok(!menu.classList.contains('visible'));

	shell.fire(blocker, 'click', { isTrusted: false });
	assert.equal(
		shellEvents(shell.calls).filter((call) => call.eventType === 'shell_close_layer').length,
		0);
	shell.fire(blocker, 'click');
	assert.equal(lastShellEvent(shell).eventType, 'shell_close_layer');

	shell.api.setBlocked({ blocked: false }, shell.token);
	assert.ok(!shell.element('root').classList.contains('blocked'));
});

test('buttons render layouts, colors, progress and icons', () => {
	const shell = boot();
	shell.api.setButton({
		name: 'main',
		text: 'Open',
		visible: true,
		active: true,
		color: '#ff0000',
		textColor: '#ffffff',
	}, shell.token);
	assert.ok(shell.element('footer').classList.contains('visible'));
	assert.ok(shell.element('buttons-wrap').classList.contains('visible'));
	assert.equal(rootVar(shell, '--footer-gap'), 'var(--footer-button-skip)');
	let buttons = findAll(shell.element('buttons'), 'shell-button');
	assert.equal(buttons.length, 1);
	assert.equal(buttons[0].style.background, '#ff0000');
	assert.equal(buttons[0].style.color, '#ffffff');
	assert.equal(buttons[0].disabled, false);
	assert.match(textOf(buttons[0]), /Open/);

	shell.api.setButton({
		name: 'main',
		progress: true,
	}, shell.token);
	assert.ok(findAll(shell.element('buttons'), 'button-spinner')[0]
		.classList.contains('visible'));

	shell.api.setButton({
		name: 'secondary',
		text: 'Cancel',
		visible: true,
		active: false,
		position: 'top',
	}, shell.token);
	buttons = findAll(shell.element('buttons'), 'shell-button');
	assert.equal(shell.element('buttons').dataset.layout, 'vertical');
	assert.match(textOf(buttons[0]), /Cancel/);
	assert.match(textOf(buttons[1]), /Open/);
	assert.equal(buttons[0].disabled, true);

	shell.api.setButton({ name: 'secondary', position: 'bottom' }, shell.token);
	buttons = findAll(shell.element('buttons'), 'shell-button');
	assert.equal(shell.element('buttons').dataset.layout, 'vertical');
	assert.match(textOf(buttons[0]), /Open/);
	assert.match(textOf(buttons[1]), /Cancel/);

	shell.api.setButton({ name: 'secondary', position: 'left' }, shell.token);
	buttons = findAll(shell.element('buttons'), 'shell-button');
	assert.equal(shell.element('buttons').dataset.layout, 'horizontal');
	assert.match(textOf(buttons[0]), /Cancel/);
	assert.match(textOf(buttons[1]), /Open/);

	shell.api.setButton({
		name: 'main',
		iconCustomEmojiId: '42',
		iconGeneration: 'gen-1',
	}, shell.token);
	assert.equal(lastShellEvent(shell).eventType, 'shell_request_button_icon');
	assert.deepEqual(lastShellEvent(shell).eventData, { name: 'main' });
	buttons = findAll(shell.element('buttons'), 'shell-button');
	assert.ok(buttons[1].querySelectorAll('.button-icon')[0]
		.classList.contains('pending'));

	shell.api.setButtonIcon({
		name: 'main',
		generation: 'gen-1',
		icon: { url: 'https://example.com/icon.png' },
	}, shell.token);
	buttons = findAll(shell.element('buttons'), 'shell-button');
	const icon = buttons[1].querySelectorAll('.button-icon')[0];
	assert.ok(icon.classList.contains('visible'));
	assert.ok(!icon.classList.contains('pending'));
	assert.equal(icon.style.backgroundImage, 'url(https://example.com/icon.png)');

	shell.api.setButton({ name: 'main', visible: false }, shell.token);
	shell.api.setButton({ name: 'secondary', visible: false }, shell.token);
	assert.ok(!shell.element('footer').classList.contains('visible'));
	assert.equal(rootVar(shell, '--footer-gap'), 'var(--disclosure-skip)');
});

test('button clicks are forwarded to the frame after load', () => {
	const shell = boot();
	shell.api.setButton({
		name: 'main',
		text: 'Open',
		visible: true,
		active: true,
	}, shell.token);
	const button = findAll(shell.element('buttons'), 'shell-button')[0];
	shell.fire(button, 'click');
	assert.equal(posted(shell).length, 0);
	loadFrame(shell);
	const events = posted(shell).map((entry) => entry.message.eventType);
	assert.ok(events.includes('main_button_pressed'));
	shell.fire(button, 'click');
	const pressed = posted(shell).at(-1);
	assert.equal(pressed.message.eventType, 'main_button_pressed');
	assert.equal(pressed.origin, '*');
});

test('fullscreen state changes layout and reaches the frame', () => {
	const shell = boot();
	shell.api.setButton({
		name: 'main',
		text: 'Open',
		visible: true,
		active: true,
	}, shell.token);
	loadFrame(shell);
	shell.api.nativeEvent(
		'fullscreen_changed',
		{ is_fullscreen: true },
		shell.token);
	assert.ok(shell.element('root').classList.contains('fullscreen'));
	assert.equal(rootVar(shell, '--footer-gap'), '0px');
	const forwarded = posted(shell).at(-1);
	assert.equal(forwarded.message.eventType, 'fullscreen_changed');
	assert.deepEqual(forwarded.message.eventData, { is_fullscreen: true });

	shell.api.nativeEvent(
		'fullscreen_changed',
		{ is_fullscreen: false },
		shell.token);
	assert.ok(!shell.element('root').classList.contains('fullscreen'));
	assert.equal(rootVar(shell, '--footer-gap'), 'var(--footer-button-skip)');

	shell.api.setButton({ name: 'main', visible: false }, shell.token);
	assert.equal(rootVar(shell, '--footer-gap'), 'var(--disclosure-skip)');
});

test('header drag and resize handles report trusted pointer events', () => {
	const shell = boot();
	const header = shell.element('header');
	const back = shell.element('back');
	const handle = shell.document.querySelectorAll('.resize-handle')[0];

	shell.fire(header, 'mousedown', {
		target: header,
		button: 0,
		clientX: 10,
		clientY: 20,
		screenX: 30,
		screenY: 40,
	});
	assert.equal(lastShellEvent(shell).eventType, 'shell_begin_move');
	assert.deepEqual(lastShellEvent(shell).eventData, {
		button: 0,
		x: 10,
		y: 20,
		rootX: 30,
		rootY: 40,
	});

	shell.fire(header, 'mousedown', { target: back, button: 0 });
	assert.equal(shellEvents(shell.calls).length, 1);

	shell.fire(header, 'mousedown', {
		target: header,
		button: 0,
		isTrusted: false,
	});
	shell.fire(header, 'mousedown', { target: header, button: 1 });
	shell.fire(header, 'mousedown', {
		target: header,
		button: 0,
		defaultPrevented: true,
	});
	assert.equal(shellEvents(shell.calls).length, 1);

	shell.fire(handle, 'mousedown', {
		target: handle,
		button: 0,
		clientX: 1,
		clientY: 2,
		screenX: 3,
		screenY: 4,
	});
	assert.equal(lastShellEvent(shell).eventType, 'shell_begin_resize');
	assert.deepEqual(lastShellEvent(shell).eventData, {
		button: 0,
		x: 1,
		y: 2,
		rootX: 3,
		rootY: 4,
		edge: 'top-left',
	});

	shell.api.setBlocked({ blocked: true }, shell.token);
	shell.fire(header, 'mousedown', { target: header, button: 0 });
	assert.equal(shellEvents(shell.calls).length, 2);
	shell.api.setBlocked({ blocked: false }, shell.token);

	shell.api.nativeEvent(
		'fullscreen_changed',
		{ is_fullscreen: true },
		shell.token);
	shell.fire(header, 'mousedown', { target: header, button: 0 });
	assert.equal(shellEvents(shell.calls).length, 2);
});

test('ripples stop on release and stay while the menu is open', () => {
	const shell = boot();
	const close = shell.element('close');
	const toggle = shell.element('menu-toggle');
	const backdrop = shell.element('menu-backdrop');
	shell.fire(close, 'mousedown', { button: 0, clientX: 4, clientY: 4 });
	assert.ok(close.classList.contains('pressed'));
	assert.ok(backdrop.classList.contains('held'));
	assert.equal(findAll(close, 'ripple').length, 1);
	shell.fire(shell.window, 'mouseup', { button: 0 });
	assert.ok(!close.classList.contains('pressed'));
	assert.ok(!backdrop.classList.contains('held'));
	assert.ok(findAll(close, 'ripple')[0].classList.contains('hiding'));
	shell.runTimers();
	assert.equal(findAll(close, 'ripple').length, 0);

	shell.api.setMenu({ items: [{ id: 'a', text: 'A' }] }, shell.token);
	shell.fire(toggle, 'click');
	assert.equal(toggle.rippleHeld, true);
	assert.equal(findAll(toggle, 'ripple').length, 1);
	shell.fire(shell.window, 'keydown', { key: 'Escape' });
	assert.equal(toggle.rippleHeld, false);
	shell.runTimers();
	assert.equal(findAll(toggle, 'ripple').length, 0);
});

test('progress, context menu and window alpha follow the shell contract', () => {
	const shell = boot({}, { windowAlphaSupported: false });
	assert.ok(shell.element('root').classList.contains('no-window-alpha'));
	shell.api.setProgress({ shown: true }, shell.token);
	assert.ok(shell.element('root').classList.contains('loading'));
	shell.api.setProgress({ shown: false }, shell.token);
	assert.ok(!shell.element('root').classList.contains('loading'));
	const event = shell.fire(shell.document, 'contextmenu');
	assert.equal(event.defaultPrevented, true);
});

test('the disclosure line never keeps the footer visible', () => {
	const shell = boot();
	assert.ok(!shell.element('footer').classList.contains('visible'));
	shell.api.setBottomText({ text: 'Not supported anymore' }, shell.token);
	assert.equal(shell.element('disclosure').textContent, '');
	assert.ok(!shell.element('disclosure').classList.contains('visible'));
	assert.ok(!shell.element('footer').classList.contains('visible'));
});

test('assets feed the title menu icon and the menu palette', () => {
	const shell = boot();
	shell.api.setAssets({
		titleMenuIcon: {
			url: 'https://example.com/menu.svg',
			width: 22,
			height: 24,
		},
		menuPalette: {
			bg: '#111111',
			fg: '#eeeeee',
			hoverBg: '#222222',
			ripple: '#333333',
			separator: '#444444',
			attention: '#ff0000',
		},
	}, shell.token);
	const icon = shell.element('menu-toggle-icon');
	assert.equal(icon.style.maskImage, 'url(https://example.com/menu.svg)');
	assert.equal(icon.style.webkitMaskImage, 'url(https://example.com/menu.svg)');
	assert.equal(icon.style.width, '22px');
	assert.equal(icon.style.height, '24px');
	assert.equal(rootVar(shell, '--menu-bg'), '#111111');
	assert.equal(rootVar(shell, '--menu-fg'), '#eeeeee');
	assert.equal(rootVar(shell, '--menu-hover-bg'), '#222222');
	assert.equal(rootVar(shell, '--menu-ripple'), '#333333');
	assert.equal(rootVar(shell, '--menu-separator'), '#444444');
	assert.equal(rootVar(shell, '--menu-attention'), '#ff0000');

	shell.api.setAssets({
		verifiedBadge: { url: 'https://example.com/badge.png', alt: 'Verified' },
	}, shell.token);
	assert.equal(
		shell.element('badge').style.backgroundImage,
		'url(https://example.com/badge.png)');
	shell.api.setAssets({ verifiedBadge: {} }, shell.token);
	assert.equal(shell.element('badge').style.backgroundImage, '');
	assert.equal(shell.element('badge').getAttribute('aria-label'), null);
});

test('frame messaging respects the same-origin policy', () => {
	const shell = boot({ sameOrigin: true, url: 'https://example.com/app' });
	shell.api.setButton({
		name: 'main',
		text: 'Open',
		visible: true,
		active: true,
	}, shell.token);
	const frame = loadFrame(shell);
	shell.fire(findAll(shell.element('buttons'), 'shell-button')[0], 'click');
	assert.equal(posted(shell).at(-1).origin, 'https://example.com');

	shell.fire(shell.window, 'message', {
		source: frame.contentWindow,
		origin: 'https://evil.example',
		data: { eventType: 'web_app_ready', eventData: { ok: true } },
	});
	assert.equal(webAppEvents(shell.calls).length, 0);

	shell.fire(shell.window, 'message', {
		source: frame.contentWindow,
		origin: 'https://example.com',
		data: JSON.stringify({
			eventType: 'web_app_ready',
			eventData: { ok: true },
		}),
	});
	const event = webAppEvents(shell.calls).at(-1);
	assert.equal(event.eventType, 'web_app_ready');
	assert.equal(event.origin, 'https://example.com');
	assert.deepEqual(event.eventData, { ok: true });
});

test('frame reload uses the in-page reload and falls back to a new frame', () => {
	const shell = boot();
	let frame = loadFrame(shell);
	shell.fire(shell.window, 'message', {
		source: frame.contentWindow,
		origin: 'https://example.com',
		data: { eventType: 'iframe_ready', eventData: { reload_supported: true } },
	});
	shell.api.reloadFrame({}, shell.token);
	assert.equal(posted(shell).at(-1).message.eventType, 'reload_iframe');
	shell.fire(shell.window, 'message', {
		source: frame.contentWindow,
		origin: 'https://example.com',
		data: { eventType: 'iframe_will_reload', eventData: {} },
	});
	shell.runTimers();
	assert.equal(frameOf(shell), frame);

	shell.api.reloadFrame({}, shell.token);
	shell.runTimers();
	const replaced = frameOf(shell);
	assert.notEqual(replaced, frame);
	assert.equal(replaced.src, 'https://example.com/app');
	frame = replaced;

	shell.fire(shell.window, 'message', {
		source: frame.contentWindow,
		origin: 'https://example.com',
		data: { eventType: 'iframe_ready', eventData: { reload_supported: false } },
	});
	shell.api.reloadFrame({}, shell.token);
	assert.notEqual(frameOf(shell), frame);
});

test('viewport height comes from the frame shell', () => {
	const shell = boot();
	shell.element('frame-shell').rect.height = 321;
	loadFrame(shell);
	const heights = posted(shell)
		.map((entry) => entry.message)
		.filter((message) => message.eventType === 'viewport_changed')
		.map((message) => message.eventData.height);
	assert.ok(heights.includes(321));
	assert.ok(posted(shell).every((entry) => (
		entry.message.eventType !== 'viewport_changed'
		|| entry.message.eventData.is_state_stable === true)));
	shell.posted.length = 0;
	shell.api.sendViewport({}, shell.token);
	const viewport = posted(shell).at(-1);
	assert.equal(viewport.message.eventType, 'viewport_changed');
	assert.equal(viewport.message.eventData.height, 321);
});
