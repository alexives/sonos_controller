// The script of the settings page (web_page.h), with a small stand-in for the
// browser: the order of the favorites, and what the page does while one moves.
// Not how it feels under a finger: try that on a phone.
//
//   node test_page.js
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const PAGE = path.join(__dirname, '../esphome/components/panel_settings/web_page.h');
const SCRIPT = fs.readFileSync(PAGE, 'utf8').match(/<script>\n([^]*?)<\/script>/)[1];
const TOP = 300, HEIGHT = 50, SCREEN = 600;

class Element {
  constructor(page, className = '') {
    Object.assign(this, {page, className, style: {}, dataset: {}, labels: {}, options: [{}], value: '', textContent: '',
                         innerHTML: '', length: 0});
    this.classList = {add: c => this.className += ' ' + c, remove: c => this.className = this.className.replace(' ' + c, '')};
  }
  setAttribute(name, value) { this.labels[name] = value; }
  focus() { this.page.document.activeElement = this; }
  add() { this.length++; }
  setPointerCapture(id) { this.captured = id; }
  select() { this.page.selected = this.value; }
  setSelectionRange(from, to) { this.page.selected = this.value.slice(from, to); }
  remove() { this.page.added = this.page.added.filter(e => e !== this); }
}

class Row extends Element {
  constructor(page, box, key, name, checked) {
    super(page, 'row');
    this.box = box;
    this.dataset.k = key;
    this.checked = checked;
    this.parts = {'.h': new Element(page, 'h'), '.n': new Element(page, 'n')};
    this.parts['.n'].textContent = name;
    this.parts['.h'].parentNode = this;
  }
  querySelector(what) { return this.parts[what]; }
  get offsetTop() { return TOP + this.box.children.indexOf(this) * HEIGHT; }
  get offsetHeight() { return HEIGHT; }
}

// Makes its rows from the HTML that the page writes.
class Favorites extends Element {
  children = [];
  set innerHTML(html) {
    if (this.children?.some(r => r.parts['.h'] === this.page.document.activeElement))
      this.page.document.activeElement = null;
    this.children = [...html.matchAll(/<div class="row" data-k="(\w+)"><button type="button" class="h">.*?class="n">(.*?)<.*?type="checkbox"[^>]*?( checked)?><\/label><\/div>/g)]
      .map(m => new Row(this.page, this, m[1], m[2], !!m[3]));
  }
  insertBefore(row, next) {
    this.children = this.children.filter(r => r !== row);
    this.children.splice(next ? this.children.indexOf(next) : this.children.length, 0, row);
    this.page.document.activeElement = null;  // as in a browser
  }
}

const settle = () => new Promise(done => setImmediate(done));
const key = i => (0xa0000000 + i).toString(16);

class Page {
  constructor(count = 5) {
    this.elements = {};
    this.requests = [];
    this.timers = new Map();
    this.timer = 0;
    this.frames = [];
    this.scrolled = 0;
    this.keys = Array.from({length: count}, (_, i) => key(i));
    this.own = false;
    this.added = [];     // elements that the script made
    this.copies = true;  // the browser lets a page copy
    this.selection = null;
    const page = this;
    this.document = {
      activeElement: null,
      getElementById: id => this.elements[id] ??= id === 'favs' ? new Favorites(this) : new Element(this),
      querySelector: () => new Element(this),
      querySelectorAll: () => [],
      createElement: () => new Element(this),
      body: {append: e => { this.added.push(e); }},
      execCommand: what => {
        assert.equal(what, 'copy');
        assert.equal(this.added.length, 1);  // only what is on the page can be copied
        if (this.copies)
          this.copied = this.selected;
        return this.copies;
      },
    };
    this.window = vm.createContext({
      document: this.document,
      URLSearchParams,
      navigator: {},  // no clipboard: the page is plain HTTP
      getSelection: () => ({isCollapsed: !this.selection, selectAllChildren: e => { this.selection = e; }}),
      Option: class {},
      location: {reload: () => this.reloaded = true},
      innerHeight: SCREEN,
      get scrollY() { return page.scrolled; },
      scrollBy: (x, y) => { this.scrolled += y; },
      requestAnimationFrame: fn => { this.frames.push(fn); },
      setInterval: () => 0,
      setTimeout: (fn, ms) => { const id = ++this.timer; this.timers.set(id, {fn, ms}); return id; },
      clearTimeout: id => { this.timers.delete(id); },
      fetch: (url, options = {}) => new Promise((resolve, reject) => {
        const answer = (status, body = '') =>
          resolve({ok: status === 200, status, text: async () => body});
        this.requests.push({url, body: options.body, type: options.headers?.['Content-Type'], answer, fail: reject});
      }),
    });
    vm.runInContext(SCRIPT, this.window);
  }
  // Open and filled.
  static async open(count) {
    const page = new Page(count);
    page.next('/api/log').answer(200, '');
    page.next('/api/diagnostics').answer(200, '');
    await page.state();
    return page;
  }
  get(name) { return vm.runInContext(name, this.window); }
  // The oldest request that has no answer yet.
  next(url) {
    const i = this.requests.findIndex(r => r.url === url);
    assert.notEqual(i, -1, `no request to ${url}`);
    return this.requests.splice(i, 1)[0];
  }
  asked(url) { return this.requests.filter(r => r.url === url).length; }
  json(keys = this.keys) {
    return JSON.stringify({ip: '', version: '', rooms: [], default_room: '', zones: [], tz: '', update_hour: 3,
                           fav_order: this.own,
                           favs: keys.map(k => ({key: k, t: 'Name ' + k, svc: '', art: '', shown: true}))});
  }
  // Answers a request for the state.
  async state(keys) {
    this.next('/api/state').answer(200, this.json(keys));
    await settle();
  }
  get rows() { return this.document.getElementById('favs').children; }
  get order() { return this.rows.map(r => r.dataset.k); }
  get toast() { return this.document.getElementById('toast').textContent; }
  handle(i) { return this.rows[i].parts['.h']; }
  pointer(h, type, y, extra = {}) {
    h['onpointer' + type]?.({pointerId: 1, isPrimary: true, button: 0, clientY: y, currentTarget: h, ...extra});
  }
  // The next picture of the screen, so many milliseconds after the last one.
  frame(ms = 16) {
    this.clock = (this.clock ?? 1000) + ms;
    this.frames.splice(0).forEach(fn => fn(this.clock));
  }
  // From the middle of a row, over so many pixels.
  drag(i, dy) {
    const h = this.handle(i), at = TOP + i * HEIGHT + 25;
    if (at > SCREEN - 70)
      this.scrolled = at - SCREEN / 2;
    const y = at - this.scrolled;
    this.pointer(h, 'down', y);
    this.pointer(h, 'move', y + dy / 2);
    this.frame();
    this.pointer(h, 'move', y + dy);
    this.frame();
    return {h, end: () => this.pointer(h, 'up', y + dy)};
  }
  press(i, name) {
    let stopped = false;
    this.handle(i).onkeydown({key: name, preventDefault: () => { stopped = true; }});
    return stopped;
  }
  runTimers(ms) {
    for (const [id, t] of [...this.timers])
      if (t.ms === ms) {
        this.timers.delete(id);
        t.fn();
      }
  }
}

const sorted = (page, ...places) => places.map(i => page.keys[i]);
const body = keys => keys.join('');

const tests = {
  place_of_a_moved_row() {
    const page = new Page();
    const place = page.get('place');
    const at = [[0, 50], [50, 50], [100, 50], [150, 50]];
    // It passes a row when its edge is over the middle of that row.
    for (const [from, dy, to] of [[0, 0, 0], [0, 25, 0], [0, 26, 1], [0, 75, 1], [0, 76, 2], [0, 999, 3],
                                  [3, 0, 3], [3, -24, 3], [3, -26, 2], [3, -76, 1], [3, -999, 0],
                                  [1, 24, 1], [1, 26, 2], [1, -26, 0]])
      assert.equal(place(at, from, dy), to, `row ${from} by ${dy}`);
    // Rows of other heights: a high one takes a longer way to pass.
    assert.equal(place([[0, 40], [40, 100]], 0, 49), 0);
    assert.equal(place([[0, 40], [40, 100]], 0, 51), 1);
    assert.equal(place([[0, 50]], 0, 80), 0);
  },

  async a_drag_saves_once() {
    const page = await Page.open();
    const {h, end} = page.drag(0, 110);
    // The others make room, and nothing is sent yet.
    assert.deepEqual(page.rows.map(r => r.style.transform),
                     ['translateY(110px)', 'translateY(-50px)', 'translateY(-50px)', 'translateY(0px)', 'translateY(0px)']);
    assert.equal(h.captured, 1);
    assert.match(page.rows[0].className, /drag/);
    assert.equal(page.asked('/api/fav_order'), 0);
    assert.deepEqual(page.order, page.keys);
    end();
    const now = sorted(page, 1, 2, 0, 3, 4);
    assert.deepEqual(page.order, now);
    assert.ok(page.rows.every(r => r.style.transform === '' && r.className === 'row'));
    assert.equal(page.asked('/api/fav_order'), 1);
    const request = page.next('/api/fav_order');
    assert.equal(request.body, body(now));
    assert.equal(request.type, 'text/plain');
    request.answer(200);
    await settle();
    assert.equal(page.toast, 'Saved');
    // It asks for the new state at once.
    await page.state(now);
    assert.deepEqual(page.order, now);
    assert.equal(page.asked('/api/fav_order'), 0);
  },

  async a_drag_up_and_past_the_ends() {
    const page = await Page.open();
    page.drag(3, -120).end();
    assert.equal(page.next('/api/fav_order').body, body(sorted(page, 0, 3, 1, 2, 4)));
    const far = await Page.open();
    const {end} = far.drag(1, 5000);
    assert.equal(far.rows[1].style.transform, 'translateY(150px)');  // not out of the list
    end();
    assert.equal(far.next('/api/fav_order').body, body(sorted(far, 0, 2, 3, 4, 1)));
  },

  async no_change_no_save() {
    const page = await Page.open();
    page.drag(2, 20).end();
    assert.equal(page.asked('/api/fav_order'), 0);
    // The browser took the finger away, or Escape.
    for (const stop of [h => page.pointer(h, 'cancel', 0), h => h.onlostpointercapture({pointerId: 1}), h => h.onkeydown({key: 'Escape'})]) {
      const {h, end} = page.drag(0, 110);
      stop(h);
      end();
      assert.deepEqual(page.order, page.keys);
      assert.ok(page.rows.every(r => r.style.transform === ''));
    }
    assert.equal(page.asked('/api/fav_order'), 0);
    // Only the first finger, and the left button.
    page.pointer(page.handle(0), 'down', 325, {isPrimary: false});
    page.pointer(page.handle(0), 'down', 325, {button: 2});
    assert.equal(page.get('drag'), null);
    // A second finger does not move the row of the first.
    const {h, end} = page.drag(0, 60);
    page.pointer(h, 'move', 900, {pointerId: 2});
    page.frame();
    assert.equal(page.rows[0].style.transform, 'translateY(60px)');
    page.pointer(h, 'up', 900, {pointerId: 2});
    page.pointer(page.handle(3), 'down', 475);
    end();
    assert.equal(page.next('/api/fav_order').body, body(sorted(page, 1, 0, 2, 3, 4)));
  },

  async new_data_waits() {
    const page = await Page.open();
    // Asked before the drag, answered in the middle of it.
    page.get('load')();
    const {end} = page.drag(0, 60);
    await page.state(sorted(page, 4, 3, 2, 1, 0));
    assert.deepEqual(page.order, page.keys);
    page.get('load')();
    assert.equal(page.asked('/api/state'), 0);
    end();
    const now = sorted(page, 1, 0, 2, 3, 4);
    // Nor while it saves.
    page.get('load')();
    assert.equal(page.asked('/api/state'), 0);
    page.next('/api/fav_order').answer(200);
    await settle();
    await page.state(now);
    assert.deepEqual(page.order, now);
  },

  async old_data_after_the_save() {
    const page = await Page.open();
    page.get('load')();
    page.drag(0, 60).end();
    page.next('/api/fav_order').answer(200);
    await settle();
    // This answer is from before the drag.
    page.requests.find(r => r.url === '/api/state').answer(200, page.json().replace('Name', 'Old'));
    await settle();
    assert.deepEqual(page.order, sorted(page, 1, 0, 2, 3, 4));
  },

  async a_save_that_fails() {
    for (const fail of [r => r.answer(500, 'Not saved.'), r => r.answer(503), r => r.fail(new Error('no network'))]) {
      const page = await Page.open();
      page.drag(0, 110).end();
      fail(page.next('/api/fav_order'));
      await settle();
      assert.equal(page.toast, 'Not saved');
      assert.deepEqual(page.order, page.keys);  // before the next data
      assert.equal(page.asked('/api/state'), 1);
      // The same data as before still comes on the page.
      await page.state(sorted(page, 1, 0, 2, 3, 4));
      assert.deepEqual(page.order, sorted(page, 1, 0, 2, 3, 4));
    }
  },

  async a_drag_while_the_last_one_saves() {
    const page = await Page.open();
    page.drag(0, 60).end();
    page.drag(4, -60).end();
    // One after the other.
    assert.equal(page.asked('/api/fav_order'), 1);
    page.next('/api/fav_order').answer(200);
    await settle();
    const now = sorted(page, 1, 0, 2, 4, 3);
    const second = page.next('/api/fav_order');
    assert.equal(second.body, body(now));
    assert.equal(page.asked('/api/state'), 0);
    second.answer(200);
    await settle();
    assert.deepEqual(page.order, now);
    assert.equal(page.asked('/api/state'), 1);
  },

  async a_save_that_fails_in_a_drag() {
    const page = await Page.open();
    page.drag(0, 60).end();
    const {end} = page.drag(4, -60);
    page.next('/api/fav_order').answer(500);
    await settle();
    // The row stays under the finger; the end of this drag saves it all.
    assert.notEqual(page.get('drag'), null);
    assert.deepEqual(page.order, sorted(page, 1, 0, 2, 3, 4));
    end();
    assert.equal(page.next('/api/fav_order').body, body(sorted(page, 1, 0, 2, 4, 3)));
  },

  async the_keys_move_a_row() {
    const page = await Page.open();
    page.handle(1).focus();
    assert.ok(page.press(1, 'ArrowDown'));
    assert.ok(page.press(2, 'ArrowDown'));
    const now = sorted(page, 0, 2, 3, 1, 4);
    assert.deepEqual(page.order, now);
    assert.equal(page.document.activeElement, page.handle(3));
    assert.match(page.handle(3).labels['aria-label'], new RegExp(`^Move Name ${page.keys[1]}, 4 of 5\\.`));
    assert.match(page.handle(1).labels['aria-label'], /, 2 of 5\./);
    // Saved when the keys rest, and no new data until then.
    page.get('load')();
    assert.equal(page.requests.length, 0);
    page.runTimers(700);
    assert.equal(page.next('/api/fav_order').body, body(now));
    assert.equal(page.requests.length, 0);

    const other = await Page.open();
    // At the ends it stays, and the page does not scroll in its place.
    assert.ok(other.press(0, 'ArrowUp') && other.press(4, 'ArrowDown') && !other.press(2, 'a'));
    assert.deepEqual(other.order, other.keys);
    assert.ok(other.press(4, 'ArrowUp'));
    assert.deepEqual(other.order, sorted(other, 0, 1, 2, 4, 3));
    // A touch of a handle before that time does not lose it.
    other.drag(0, 5).end();
    assert.equal(other.next('/api/fav_order').body, body(sorted(other, 0, 1, 2, 4, 3)));
  },

  async new_data_keeps_the_focus() {
    const page = await Page.open();
    page.handle(2).focus();
    page.get('load')();
    await page.state(sorted(page, 2, 0, 1, 3, 4));
    assert.equal(page.document.activeElement, page.handle(0));
  },

  async a_select_with_the_focus() {
    const page = await Page.open();
    const room = page.document.getElementById('default_room'), zone = page.document.getElementById('tz');
    room.tagName = zone.tagName = 'SELECT';
    const answer = async (known, rooms) => {
      page.get('load')();
      const s = {...JSON.parse(page.json()), rooms_known: known, rooms};
      page.next('/api/state').answer(200, JSON.stringify(s));
      await settle();
    };
    const kitchen = [{uuid: 'K', name: 'Kitchen', shown: true}], bath = [{uuid: 'B', name: 'Bath', shown: true}];
    await answer(false, []);
    // The rooms come while the list that waits for them is open.
    room.focus();
    await answer(true, kitchen);
    assert.match(room.innerHTML, /Kitchen/);
    // Then it is a list like the others: new data waits.
    await answer(true, bath);
    assert.match(room.innerHTML, /Kitchen/);
    page.document.activeElement = null;
    await answer(false, []);
    zone.focus();
    await answer(true, bath);
    assert.doesNotMatch(room.innerHTML, /Bath/);
  },

  async the_page_scrolls_at_the_edges() {
    const page = await Page.open(40);
    const h = page.handle(0);
    page.pointer(h, 'down', 325);
    page.frame();
    assert.equal(page.scrolled, 0);
    page.pointer(h, 'move', SCREEN - 20);
    for (let i = 0; i < 100; i++)
      page.frame();
    assert.ok(Math.abs(page.scrolled - 1000) < 1e-6);
    // As fast on a screen with twice as many pictures.
    for (let i = 0; i < 100; i++)
      page.frame(8);
    assert.ok(Math.abs(page.scrolled - 1500) < 1e-6);
    // The row follows the finger over the scrolled page.
    assert.equal(page.rows[0].style.transform, `translateY(${SCREEN - 20 - 325 + page.scrolled}px)`);
    page.pointer(h, 'move', 20);
    for (let i = 0; i < 20; i++)
      page.frame();
    assert.ok(Math.abs(page.scrolled - 1300) < 1e-6);
    // At the end of the list there is nothing to scroll to.
    page.pointer(h, 'move', SCREEN - 20);
    for (let i = 0; i < 1000; i++)
      page.frame();
    const stop = page.scrolled;
    page.frame();
    assert.equal(page.scrolled, stop);
    page.pointer(h, 'up', SCREEN - 20);
    assert.equal(page.order.at(-1), page.keys[0]);
  },

  async a_tap_at_the_edge_moves_nothing() {
    const page = await Page.open(20);
    const frames = () => { for (let i = 0; i < 10; i++) page.frame(); };
    // Row 5 is 25 px from the bottom, and row 6 is then 40 px from the top.
    for (const [row, scrolled] of [[5, 0], [6, 585]]) {
      page.scrolled = scrolled;
      const y = TOP + row * HEIGHT + 25 - scrolled, h = page.handle(row), out = scrolled ? -1 : 1;
      page.pointer(h, 'down', y);
      frames();
      page.pointer(h, 'move', y + 3 * out);  // no finger is still
      frames();
      page.pointer(h, 'move', y - 10 * out);  // away from the edge
      frames();
      assert.equal(page.scrolled, scrolled);
      page.pointer(h, 'up', y);
      assert.deepEqual(page.order, page.keys);
      assert.equal(page.asked('/api/fav_order'), 0);
      // Towards the edge it scrolls.
      page.pointer(h, 'down', y);
      page.frame();
      page.pointer(h, 'move', y + 8 * out);
      frames();
      assert.ok((page.scrolled - scrolled) * out > 10);
      page.pointer(h, 'cancel', y);
      // And when it comes back from the middle, short of where it began.
      page.scrolled = scrolled;
      page.pointer(h, 'down', y);
      page.frame();
      page.pointer(h, 'move', SCREEN / 2);
      page.frame();
      page.pointer(h, 'move', y - 2 * out);
      frames();
      assert.ok((page.scrolled - scrolled) * out > 10);
      page.pointer(h, 'cancel', y);
    }
  },

  async a_key_in_a_save_that_fails() {
    const page = await Page.open();
    page.drag(0, 60).end();
    page.press(3, 'ArrowDown');
    page.next('/api/fav_order').answer(500);
    await settle();
    assert.deepEqual(page.order, page.keys);
    // The key's own save has nothing to send, and must not say "Saved".
    page.runTimers(700);
    await settle();
    assert.equal(page.toast, 'Not saved');
    assert.equal(page.asked('/api/fav_order'), 0);
  },

  async the_order_from_sonos() {
    const page = await Page.open();
    const button = page.document.getElementById('fav_sonos');
    assert.equal(button.style.display, 'none');
    page.own = true;
    page.get('load')();
    await page.state();
    assert.equal(button.style.display, '');
    button.onclick();
    const request = page.next('/api/fav_order');
    assert.equal(request.body, 'sonos');
    page.own = false;
    request.answer(200);
    await settle();
    await page.state(sorted(page, 3, 0, 1, 2, 4));
    assert.equal(button.style.display, 'none');
    assert.deepEqual(page.order, sorted(page, 3, 0, 1, 2, 4));
  },

  async a_very_long_list() {
    const page = await Page.open(300);
    page.drag(299, -60).end();
    let request = page.next('/api/fav_order');
    assert.equal(request.body, body(page.keys.slice(0, 256)));
    request.answer(200);
    await settle();
    assert.match(page.toast, /first 256/);
    await page.state(page.keys);
    page.drag(299, -20000).end();
    request = page.next('/api/fav_order');
    assert.equal(request.body, body([page.keys[299], ...page.keys.slice(0, 255)]));
    request.answer(200);
    await settle();
    assert.equal(page.toast, 'Saved');
  },

  async updates_of_a_panel_and_a_dial() {
    for (const [dial, name] of [[false, 'panel'], [true, 'Dial']]) {
      const page = await Page.open();
      const show = state => page.get('render')({...JSON.parse(page.json()), dial, ring_group: 0, max_volume: 100,
                                                updates: true, update: {state, latest: '1.2.3', notes: ''}});
      const element = id => page.document.getElementById(id);
      show('none');
      assert.equal(element('upd').style.display, 'none');
      assert.equal(element('upd_none').textContent, `This ${name} has the newest version.`);
      show('available');
      assert.equal(element('upd').style.display, 'flex');
      assert.equal(element('upd_t').textContent, 'Update available');
      assert.match(element('upd_v').innerHTML, /^Version 1\.2\.3/);
      assert.equal(element('upd_btn').style.display, '');
      element('upd_btn').onclick();
      assert.equal(String(page.next('/api/set').body), 'k=install&v=1');
      assert.equal(page.toast, `Installing. The ${name} restarts when it is done.`);
      show('installing');
      assert.equal(element('upd_t').textContent, 'Installing\u2026');
      assert.equal(element('upd_btn').style.display, 'none');
    }
  },

  // An input has an icon, and everything else what it had before.
  picture_of_a_row() {
    const tile = new Page().get('tile');
    const line = tile({input: 'line'}, 0), tv = tile({input: 'tv'}, 0), none = tile({art: ''}, 0);
    assert.match(line, /^<span class="art".*<svg.*<circle.*<\/svg><\/span>$/);
    assert.match(tv, /^<span class="art".*<svg.*<rect.*<\/svg><\/span>$/);
    assert.doesNotMatch(none, /svg|undefined/);
    assert.match(tile({art: 'http://a/"b'}, 0), /^<img class="art" loading="lazy" src="http:\/\/a\/&quot;b" alt="">$/);
  },

  async other_settings_stay_a_form() {
    const page = await Page.open();
    page.get('set')('dim_after', '60');
    const request = page.next('/api/set');
    assert.equal(request.type, 'application/x-www-form-urlencoded');
    assert.equal(String(request.body), 'k=dim_after&v=60');
  },

  async copies_the_diagnostics() {
    const page = await Page.open(), box = page.document.getElementById('diag');
    const copy = () => page.document.getElementById('diag_btn').onclick();
    await copy();
    assert.equal(page.copied, undefined);  // nothing there yet: it says so, and asks again
    assert.equal(page.toast, 'Not ready. Try again.');
    const text = 'Sonos Panel, version 1.4.0\n<b>Rooms: 8';
    page.next('/api/diagnostics').answer(200, text);
    await settle();
    assert.equal(box.textContent, text);
    assert.equal(box.innerHTML, '');
    await copy();
    assert.equal(page.copied, text);
    assert.equal(page.toast, 'Copied');
    assert.equal(page.added.length, 0);
    assert.equal(page.selection, null);
  },

  async selects_the_diagnostics_when_it_cannot_copy() {
    const page = await Page.open(), box = page.document.getElementById('diag');
    page.get('diag')();
    page.next('/api/diagnostics').answer(200, 'text');
    await settle();
    page.copies = false;
    await page.document.getElementById('diag_btn').onclick();
    assert.equal(page.selection, box);
    assert.match(page.toast, /^Not copied/);
    // New text would take the selection away.
    page.get('diag')();
    assert.equal(page.asked('/api/diagnostics'), 0);
    page.selection = null;
    page.get('diag')();
    assert.equal(page.asked('/api/diagnostics'), 1);
    // Another way to copy, where the browser has it.
    page.window.navigator.clipboard = {writeText: async t => { page.copied = t; }};
    await page.document.getElementById('diag_btn').onclick();
    assert.equal(page.copied, 'text');
    assert.equal(page.toast, 'Copied');
  },

  async keeps_the_diagnostics_after_a_failed_request() {
    const page = await Page.open(), box = page.document.getElementById('diag');
    page.get('diag')();
    page.next('/api/diagnostics').answer(200, 'text');
    await settle();
    page.get('diag')();
    page.next('/api/diagnostics').answer(503, 'Not enough RAM now. Try again.');
    await settle();
    page.get('diag')();
    page.next('/api/diagnostics').fail(new Error('offline'));
    await settle();
    assert.equal(box.textContent, 'text');
  },
};

// Node also ends when a test waits for something that never comes.
process.exitCode = 1;
(async () => {
  let failed = 0;
  for (const [name, test] of Object.entries(tests)) {
    try {
      await test();
      console.log(`ok   ${name}`);
    } catch (e) {
      failed++;
      console.log(`FAIL ${name}: ${e.stack}`);
    }
  }
  console.log(`${Object.keys(tests).length - failed} passed, ${failed} failed`);
  process.exit(failed ? 1 : 0);
})();
