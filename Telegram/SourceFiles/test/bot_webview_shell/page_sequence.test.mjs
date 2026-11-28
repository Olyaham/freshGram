// Install beside shell_fixture.mjs in Telegram/SourceFiles/test/bot_webview_shell.
// Exercises the real page.js through the existing fake DOM, no new dependencies.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { loadShell, shellEvents } from './shell_fixture.mjs';

const seedBase = Number(process.env.FG_SEED ?? 0x7f47cafe) >>> 0;
const cases = Number(process.env.FG_CASES ?? 512);
const steps = Number(process.env.FG_STEPS ?? 256);
for (const n of [cases, steps]) assert.ok(Number.isSafeInteger(n) && n > 0);
const replay = process.env.FG_TRACE ? JSON.parse(process.env.FG_TRACE) : null;
if (replay) {
  assert.ok(['menu', 'frame'].includes(replay.suite), 'FG_TRACE needs a known suite');
  assert.ok(Number.isSafeInteger(replay.seed), 'FG_TRACE needs an integer seed');
  assert.ok(Array.isArray(replay.commands), 'FG_TRACE needs a commands array');
}
const regressions = JSON.parse(readFileSync(
  new URL('./page_sequence.regressions.json', import.meta.url),
  'utf8',
));
function rng(seed) {
  let x = seed || 1;
  return () => { x ^= x << 13; x ^= x >>> 17; x ^= x << 5; return x >>> 0; };
}
function boot() {
  const s = loadShell();
  s.api.bootstrap({ title: 'Test', url: 'https://example.com/app',
    sameOrigin: true, menuVisible: true, backVisible: false,
    colors: { bodyBg: '#ffffff', titleBg: '#000000', bottomBg: '#ffffff' },
    metrics: {}, assets: {} }, s.token);
  return s;
}
function eq(actual, expected, invariant) {
  assert.deepEqual(actual, expected, invariant);
}
function failure(run, trace) {
  try { run(trace); return null; } catch (e) { return e; }
}
// Delta-debugging: delete contiguous chunks while keeping the same invariant failure.
function shrink(run, trace, original) {
  let out = trace.slice(), granularity = 2;
  const signature = e => `${e?.name}:${String(e?.message).split('\n')[0]}`;
  while (out.length > 1) {
    const width = Math.ceil(out.length / granularity);
    let changed = false;
    for (let i = 0; i < out.length; i += width) {
      const candidate = out.slice(0, i).concat(out.slice(i + width));
      if (!candidate.length) continue;
      if (signature(failure(run, candidate)) === signature(original)) {
        out = candidate; granularity = Math.max(2, granularity - 1); changed = true; break;
      }
    }
    if (!changed) {
      if (granularity >= out.length) break;
      granularity = Math.min(out.length, granularity * 2);
    }
  }
  return out;
}
function checkSequences(name, suite, make, run) {
  test(name, () => {
    if (replay) {
      if (replay.suite === suite) run(replay.commands);
      return;
    }
    for (const regression of regressions.filter(item => item.suite === suite)) {
      run(regression.commands);
    }
    for (let i = 0; i < cases; ++i) {
      const seed = (seedBase + Math.imul(i, 0x9e3779b9)) >>> 0;
      const trace = make(rng(seed), steps);
      const error = failure(run, trace);
      if (error) {
        const minimal = shrink(run, trace, error);
        const replayTrace = JSON.stringify({
          suite,
          seed,
          commands: minimal,
        });
        assert.fail(`${error.stack}\nFG_TRACE='${replayTrace}'`);
      }
    }
  });
}

const menuOps = ['toggle', 'untrusted', 'blur', 'escape', 'backdrop', 'outside',
  'block', 'unblock', 'hide', 'show', 'empty', 'populate', 'foreign', 'reload', 'action'];
function menuTrace(next, length) {
  return Array.from({length}, () => menuOps[next() % menuOps.length]);
}
function runMenu(trace) {
  const s = boot(), el = s.element;
  let open = false, blocked = false, visible = true, hasItems = false;
  let requests = 0, actions = 0;
  const items = [{id:'a', text:'A'}];
  for (const op of trace) {
    const toggle = el('menu-toggle');
    switch (op) {
      case 'toggle':
        // Fake DOM does not implement native disabled/hidden click suppression.
        if (visible && hasItems) {
          s.fire(toggle, 'click');
          if (!blocked) { if (!open) ++requests; open = !open; }
        } break;
      case 'untrusted': s.fire(toggle,'click',{isTrusted:false}); break;
      case 'blur': s.fire(s.window,'blur'); open=false; break;
      case 'escape': s.fire(s.window,'keydown',{key:'Escape'}); open=false; break;
      case 'backdrop': s.fire(el('menu-backdrop'),'mousedown'); open=false; break;
      case 'outside': s.fire(s.document,'mousedown',{target:el('root')}); open=false; break;
      case 'block': s.api.setBlocked({blocked:true},s.token); blocked=true; open=false; break;
      case 'unblock': s.api.setBlocked({blocked:false},s.token); blocked=false; break;
      case 'hide': s.api.setChrome({menuVisible:false},s.token); visible=false; open=false; break;
      case 'show': s.api.setChrome({menuVisible:true},s.token); visible=true; break;
      case 'empty': s.api.setMenu({items:[]},s.token); hasItems=false; open=false; break;
      case 'populate': s.api.setMenu({items},s.token); hasItems=true; break;
      case 'foreign':
        s.api.setBlocked({blocked:!blocked},'wrong');
        s.api.setChrome({menuVisible:!visible},'wrong');
        s.api.setMenu({items:hasItems?[]:items},'wrong');
        s.api.reloadFrame({},'wrong'); break;
      case 'reload': s.api.reloadFrame({},s.token); open=false; break;
      case 'action':
        if (open) {
          const item = el('menu').querySelectorAll('.menu-item')[0];
          assert.ok(item, 'open menu must contain action');
          s.fire(item,'click'); ++actions; open=false;
        } break;
      default: throw new Error(`unknown operation ${op}`);
    }
    const displayed = open && visible && hasItems && !blocked;
    eq(el('menu').classList.contains('visible'),displayed,'menu model');
    eq(el('menu-backdrop').classList.contains('visible'),displayed,'backdrop model');
    eq(toggle.classList.contains('active'),displayed,'toggle active model');
    eq(toggle.classList.contains('hidden'),!visible,'menu visibility');
    eq(toggle.disabled,!visible||!hasItems,'menu disabled model');
    eq(el('root').classList.contains('blocked'),blocked,'blocked model');
    const events=shellEvents(s.calls);
    eq(events.filter(e=>e.eventType==='shell_menu_request').length,requests,'menu request cardinality');
    eq(events.filter(e=>e.eventType==='shell_menu_action').length,actions,'menu action cardinality');
  }
}
checkSequences(
  'stateful menu: model after every transition',
  'menu',
  menuTrace,
  runMenu,
);

const frameOps=['send','send','foreign','reload','load','stale_load','stale_message','foreign_message'];
function frameTrace(next,length) {
  return Array.from({length},()=>frameOps[next()%frameOps.length]);
}
function runFrame(trace) {
  const s=boot();
  const current=()=>s.element('frame-wrap').children[0];
  let frame=current(), previous=[], loaded=false, seq=0, queue=[], expected=[];
  const type='fg_property_event';
  const load=()=>{s.fire(frame,'load'); if(!loaded){expected.push(...queue);queue=[];loaded=true;}};
  for(const op of trace){
    switch(op){
      case 'send': {
        // Keep this suite below the bounded queue limit; queue overflow is a separate contract.
        if(!loaded && queue.length>=4) load();
        const id=++seq;
        s.api.nativeEvent(type,{id},s.token);
        (loaded?expected:queue).push(id);break;
      }
      case 'foreign':
        s.api.nativeEvent(type,{id:++seq},'wrong');
        s.api.reloadFrame({},'wrong');
        eq(current(),frame,'foreign reload must preserve iframe');break;
      case 'reload':
        previous.push(frame);s.api.reloadFrame({},s.token);frame=current();
        assert.notEqual(frame,previous.at(-1),'reload must replace iframe');
        loaded=false;queue=[];break;
      case 'load':load();break;
      case 'stale_load':
        if(previous.length)s.fire(previous.at(-1),'load');break;
      case 'stale_message':
      case 'foreign_message': {
        const stale=op==='stale_message';
        if(stale&&!previous.length)break;
        const before=s.calls.length;
        s.fire(s.window,'message',{source:stale?previous.at(-1).contentWindow:frame.contentWindow,
          origin:stale?'https://example.com':'https://foreign.example',
          data:JSON.stringify({eventType:'fg_property_inbound',eventData:{id:seq}})});
        eq(s.calls.length,before,'stale or foreign iframe may not reach native');break;
      }
      default:throw new Error(`unknown operation ${op}`);
    }
    const actual=s.posted.map(e=>({origin:e.origin,msg:JSON.parse(e.message)}))
      .filter(e=>e.msg.eventType===type);
    eq(actual.map(e=>e.msg.eventData.id),expected,'frame generation FIFO / exactly once');
    assert.ok(actual.every(e=>e.origin==='https://example.com'),'same-origin target restriction');
    eq(s.element('frame-wrap').children.length,1,'one current iframe');
  }
  load();
  eq(s.posted.map(e=>JSON.parse(e.message)).filter(e=>e.eventType===type).map(e=>e.eventData.id),expected,'final queue drain');
}
checkSequences(
  'stateful iframe: generation, origin, queue and replay',
  'frame',
  frameTrace,
  runFrame,
);
