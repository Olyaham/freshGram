// A minimal browser stand-in for the external bot webview shell tests.
//
// jsdom is not available in every build environment, so the shell page is
// evaluated against the real body.html parsed into these tiny fake nodes.
// Only the DOM surface used by page.js is implemented, which keeps the
// behaviour tests independent from native WebKitGTK.

import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
export const repositoryRoot = path.resolve(here, '../../../..');
export const shellDirectory = process.env.FG_SHELL_DIR
	? path.resolve(process.env.FG_SHELL_DIR)
	: path.join(repositoryRoot, 'Telegram/Resources/bot_webview_shell_html');

export function readShellFile(name) {
	return fs.readFileSync(path.join(shellDirectory, name), 'utf8');
}

export class FakeClassList {
	constructor(element) {
		this.element = element;
		this.names = new Set();
	}

	add(...names) {
		for (const name of names) {
			if (name) {
				this.names.add(name);
			}
		}
	}

	remove(...names) {
		for (const name of names) {
			this.names.delete(name);
		}
	}

	toggle(name, force) {
		const enabled = (force === undefined)
			? !this.names.has(name)
			: !!force;
		if (enabled) {
			this.names.add(name);
		} else {
			this.names.delete(name);
		}
		return enabled;
	}

	contains(name) {
		return this.names.has(name);
	}
}

export class FakeStyle {
	constructor() {
		this.properties = new Map();
	}

	setProperty(name, value) {
		this.properties.set(name, String(value));
	}

	getPropertyValue(name) {
		return this.properties.get(name) || '';
	}
}

export class FakeElement {
	constructor(tagName, document) {
		this.ownerDocument = document;
		this.tagName = tagName.toUpperCase();
		this.children = [];
		this.parentNode = null;
		this.attributes = Object.create(null);
		this.classList = new FakeClassList(this);
		this.style = new FakeStyle();
		this.listeners = new Map();
		this.dataset = Object.create(null);
		this.disabled = false;
		this.text = '';
		this.rect = {
			left: 0,
			top: 0,
			width: 320,
			height: 240,
		};
		this._id = '';
	}

	get id() {
		return this._id;
	}

	set id(value) {
		this._id = String(value);
		this.attributes.id = this._id;
		this.ownerDocument.rememberId(this);
	}

	get src() {
		return this.attributes.src || '';
	}

	set src(value) {
		this.setAttribute('src', value);
	}

	get className() {
		return Array.from(this.classList.names).join(' ');
	}

	set className(value) {
		this.classList.names = new Set(String(value).split(/\s+/).filter(Boolean));
	}

	get textContent() {
		if (this.children.length) {
			return this.children.map((child) => child.textContent).join('');
		}
		return this.text;
	}

	set textContent(value) {
		this.children = [];
		this.text = String(value);
	}

	appendChild(node) {
		if (node.parentNode) {
			node.parentNode.removeChild(node);
		}
		this.children.push(node);
		node.parentNode = this;
		return node;
	}

	removeChild(node) {
		const index = this.children.indexOf(node);
		if (index >= 0) {
			this.children.splice(index, 1);
			node.parentNode = null;
		}
		return node;
	}

	remove() {
		if (this.parentNode) {
			this.parentNode.removeChild(this);
		}
	}

	setAttribute(name, value) {
		this.attributes[name] = String(value);
		if (name === 'id') {
			this.id = value;
		} else if (name === 'class') {
			this.className = value;
		} else if (name.startsWith('data-')) {
			const key = name.slice(5).replace(/-([a-z])/g, (_, ch) => ch.toUpperCase());
			this.dataset[key] = String(value);
		}
	}

	getAttribute(name) {
		return Object.prototype.hasOwnProperty.call(this.attributes, name)
			? this.attributes[name]
			: null;
	}

	removeAttribute(name) {
		delete this.attributes[name];
	}

	hasAttribute(name) {
		return Object.prototype.hasOwnProperty.call(this.attributes, name);
	}

	addEventListener(type, handler) {
		if (!this.listeners.has(type)) {
			this.listeners.set(type, []);
		}
		this.listeners.get(type).push(handler);
	}

	removeEventListener(type, handler) {
		const list = this.listeners.get(type);
		if (!list) {
			return;
		}
		const index = list.indexOf(handler);
		if (index >= 0) {
			list.splice(index, 1);
		}
	}

	dispatch(type, options = {}) {
		return fireEvent(this, type, options);
	}

	contains(node) {
		for (let current = node; current; current = current.parentNode) {
			if (current === this) {
				return true;
			}
		}
		return false;
	}

	matches(selector) {
		return selector.split(',').some((part) => matchesCompound(this, part));
	}

	closest(selector) {
		for (let current = this; current; current = current.parentNode) {
			if (current.matches && current.matches(selector)) {
				return current;
			}
		}
		return null;
	}

	querySelectorAll(selector) {
		const result = [];
		walk(this, (node) => {
			if (node !== this && node.matches(selector)) {
				result.push(node);
			}
		});
		return result;
	}

	getBoundingClientRect() {
		return { ...this.rect };
	}
}

function matchesCompound(element, selector) {
	let compound = selector.trim();
	if (!compound) {
		return false;
	}
	const negations = [];
	compound = compound.replace(/:not\(([^)]*)\)/g, (_, inner) => {
		negations.push(inner);
		return '';
	});
	const tokens = compound.match(/[.#]?[\w-]+|[a-z-]+/gi) || [];
	for (const token of tokens) {
		if (token.startsWith('.')) {
			if (!element.classList.contains(token.slice(1))) {
				return false;
			}
		} else if (token.startsWith('#')) {
			if (element.id !== token.slice(1)) {
				return false;
			}
		} else if (element.tagName !== token.toUpperCase()) {
			return false;
		}
	}
	for (const negation of negations) {
		if (matchesCompound(element, negation)) {
			return false;
		}
	}
	return true;
}

function walk(element, visit) {
	for (const child of element.children) {
		visit(child);
		walk(child, visit);
	}
}

export class FakeDocument {
	constructor() {
		this.listeners = new Map();
		this.ids = new Map();
		this.posted = [];
		this.title = '';
		this.root = new FakeElement('#document', this);
	}

	rememberId(element) {
		if (element.id && !this.ids.has(element.id)) {
			this.ids.set(element.id, element);
		}
	}

	createElement(tagName) {
		const element = new FakeElement(tagName, this);
		if (tagName.toLowerCase() === 'iframe') {
			element.contentWindow = {
				postMessage: (message, origin) => {
					this.posted.push({ message, origin });
				},
			};
		}
		return element;
	}

	getElementById(id) {
		return this.ids.get(id) || null;
	}

	querySelectorAll(selector) {
		const result = [];
		walk(this.root, (node) => {
			if (node.matches && node.matches(selector)) {
				result.push(node);
			}
		});
		return result;
	}

	addEventListener(type, handler) {
		if (!this.listeners.has(type)) {
			this.listeners.set(type, []);
		}
		this.listeners.get(type).push(handler);
	}

	removeEventListener(type, handler) {
		const list = this.listeners.get(type);
		if (!list) {
			return;
		}
		const index = list.indexOf(handler);
		if (index >= 0) {
			list.splice(index, 1);
		}
	}
}

function parseAttributes(source) {
	const attributes = Object.create(null);
	const pattern = /([\w:-]+)(?:\s*=\s*"([^"]*)")?/g;
	let match;
	while ((match = pattern.exec(source))) {
		attributes[match[1]] = (match[2] === undefined) ? '' : match[2];
	}
	return attributes;
}

export function parseHtml(html) {
	const document = new FakeDocument();
	const stack = [document.root];
	const pattern = /<(\/?)([a-zA-Z][\w-]*)((?:"[^"]*"|'[^']*'|[^>"'])*?)(\/?)>/g;
	let match;
	while ((match = pattern.exec(html))) {
		const closing = match[1] === '/';
		const tag = match[2].toLowerCase();
		if (closing) {
			if (stack.length > 1) {
				stack.pop();
			}
			continue;
		}
		const element = document.createElement(tag);
		const attributes = parseAttributes(match[3]);
		for (const name in attributes) {
			element.setAttribute(name, attributes[name]);
		}
		stack[stack.length - 1].appendChild(element);
		const voidTag = tag === 'meta'
			|| tag === 'br'
			|| tag === 'img'
			|| tag === 'input'
			|| tag === 'link';
		if (!voidTag && match[4] !== '/') {
			stack.push(element);
		}
	}
	return document;
}

export function fireEvent(target, type, options = {}) {
	const event = {
		type,
		target,
		currentTarget: target,
		isTrusted: true,
		defaultPrevented: false,
		propagationStopped: false,
		...options,
	};
	event.preventDefault = function() {
		this.defaultPrevented = true;
	};
	event.stopPropagation = function() {
		this.propagationStopped = true;
	};
	const list = target.listeners ? (target.listeners.get(type) || []) : [];
	for (const handler of list.slice()) {
		handler.call(target, event);
		if (event.immediateStopped) {
			break;
		}
	}
	return event;
}

export class FakeWindow {
	constructor(document) {
		this.document = document;
		this.listeners = new Map();
		this.calls = [];
		this.timers = [];
		this.nextTimer = 1;
		this.location = {
			protocol: 'https:',
			hostname: 'web.telegram.org',
			port: '',
			origin: 'https://web.telegram.org',
			href: 'https://web.telegram.org/',
		};
		this.external = {
			invoke: (payload) => {
				this.calls.push(JSON.parse(payload));
			},
		};
		this.requestAnimationFrame = (callback) => {
			callback(0);
			return 1;
		};
		this.setTimeout = (callback) => {
			const id = this.nextTimer++;
			this.timers.push({ id, callback });
			return id;
		};
		this.clearTimeout = (id) => {
			this.timers = this.timers.filter((timer) => timer.id !== id);
		};
	}

	addEventListener(type, handler) {
		if (!this.listeners.has(type)) {
			this.listeners.set(type, []);
		}
		this.listeners.get(type).push(handler);
	}

	removeEventListener(type, handler) {
		const list = this.listeners.get(type);
		if (!list) {
			return;
		}
		const index = list.indexOf(handler);
		if (index >= 0) {
			list.splice(index, 1);
		}
	}

	dispatch(type, options = {}) {
		return fireEvent(this, type, options);
	}

	runTimers() {
		const timers = this.timers;
		this.timers = [];
		for (const timer of timers) {
			timer.callback();
		}
	}
}

export function loadShell(options = {}) {
	const token = options.token || 'test-shell-token';
	const document = parseHtml(readShellFile('body.html'));
	const window = new FakeWindow(document);
	document.defaultView = window;
	if (options.windowAlphaSupported !== undefined) {
		window.TelegramDesktopWindowAlphaSupported = options.windowAlphaSupported;
	}
	const source = readShellFile('page.js').split(
		'TDESKTOP_SHELL_TOKEN_PLACEHOLDER').join(JSON.stringify(token));
	vm.runInNewContext(source, {
		window,
		document,
		URL,
		setTimeout: window.setTimeout,
		clearTimeout: window.clearTimeout,
		console,
	});
	return {
		token,
		window,
		document,
		api: window.TelegramDesktopShell,
		calls: window.calls,
		posted: document.posted,
		element: (id) => document.getElementById(id),
		fire: (target, type, eventOptions) => fireEvent(target, type, eventOptions),
		runTimers: () => window.runTimers(),
	};
}

export function shellEvents(calls) {
	return calls.filter((call) => call && call.source === 'shell');
}

export function webAppEvents(calls) {
	return calls.filter((call) => call && call.source === 'webapp');
}

export function findAll(element, className) {
	return element.querySelectorAll('.' + className);
}
