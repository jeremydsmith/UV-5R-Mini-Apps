// MARCO POLO's phone page, the bare version: RUN TEST, and does the Bluetooth link hold while the radio transmits?
// Plain JavaScript: a page from a fork is not put through the site's build. The lines are described in marco_polo.c.
const $ = id => document.getElementById(id);
const CALLS = 5, SENT = 1, BACK = 2, MISSED = 3, VOID = 4, UNKNOWN = 255;

let store = { v: 1, last: null };      // what the phone keeps
let canSave = false;                   // not before it was read, and never over something that could not be read
let run = null;                        // { id, freq, calls: {n: {state, they, theyNoise, we, weNoise}}, name, end, live, late, slow, lost, closed }
let asking = false, pressed = false;

const keep = () => { store.last = run; if (canSave) radio.save(JSON.stringify(store)); };
const fresh = (id, freq) => ({ id, freq, calls: {}, name: '', end: '', live: 0, late: 0, slow: 0, lost: 0, closed: 0 });
const running = () => !!run && !run.end;

// one line of the radio's, pushed by itself (live) or as the answer to "state"
function take(line, live) {
  const w = line.split(' ');
  if (w[0] === 'R') {
    const [id, freq] = [Number(w[1]), Number(w[2])], end = w.slice(4).join(' ');
    $('freq').textContent = (freq / 100000).toFixed(3) + ' MHz';
    if (!id) return { id };
    if (!run || run.id !== id) run = fresh(id, freq);
    run.freq = freq;
    run.end = end === 'RUNNING' ? '' : end;
    return { id };
  }
  if (w[0] !== 'C') return null;
  const [id, n, state, they, theyNoise, we, weNoise] = w.slice(1, 8).map(Number);
  if (!run || run.id !== id) run = fresh(id, 0);
  const was = run.calls[n]?.state || 0;
  if (state < was) return null;                       // an older line that came late
  if (state > SENT && was <= SENT) live ? run.live++ : run.late++;
  run.calls[n] = { state, they, theyNoise, we, weNoise };
  run.name = w.slice(8).join(' ') || run.name;
  return null;
}

const level = v => (v === 0 ? 'too strong' : '-' + v + ' dBm');
const mean = list => Math.round(list.reduce((a, b) => a + b, 0) / list.length);
function number(el, list) {
  const strong = list.includes(0);
  el.textContent = !list.length ? '--' : strong ? 'too strong' : '-' + mean(list);
  el.className = strong ? 'long' : '';
}

function draw() {
  const on = running(), go = $('go');
  go.textContent = on ? 'STOP' : 'RUN TEST';
  go.className = on ? 'stop' : '';
  const all = run ? Object.keys(run.calls).map(Number).sort((a, b) => a - b).map(n => [n, run.calls[n]]) : [];
  const back = all.filter(([, c]) => c.state === BACK).map(([, c]) => c), over = all.filter(([, c]) => c.state === BACK || c.state === MISSED);
  number($('they'), back.map(c => c.they));
  number($('we'), back.map(c => c.we));
  $('back').textContent = over.length ? back.length + '/' + over.length : '--';
  $('calls').replaceChildren(...all.map(([n, c]) => {
    const li = document.createElement('li'), a = document.createElement('span'), b = document.createElement('span');
    a.textContent = 'Call ' + n;
    b.textContent = c.state === BACK ? 'they ' + level(c.they) + ', me ' + level(c.we)
      : c.state === MISSED ? 'NO ANSWER' : c.state === VOID ? 'talked over' : 'calling...';
    if (c.state === MISSED) li.className = 'missed';
    li.append(a, b);
    return li;
  }));
  if (!run) { $('held').textContent = 'Not tested yet.'; $('detail').textContent = ''; return; }
  $('held').textContent = on ? 'Testing...' : run.closed ? 'DROPPED during the test. The radio kept the results.'
    : run.late || run.lost ? 'Held, with trouble.' : 'HELD for the whole test.';
  $('detail').textContent = 'Calls reported live: ' + run.live + ', caught up later: ' + run.late
    + '. Questions unanswered: ' + run.lost + '. Slowest answer: ' + (run.slow / 1000).toFixed(1) + ' s.';
}

function says(text) { $('say').textContent = text; }
function told() {
  if (!run) says('Ready. Open Marco Polo on the other radio too.');
  else if (!run.end) says('Testing' + (run.name ? ' with ' + run.name : '') + '...');
  else says({ DONE: 'Done' + (run.name ? ': ' + run.name : ''), STOPPED: 'Stopped' }[run.end] || run.end);
}
function shown() { keep(); draw(); told(); radio.awake(running()); }

async function state() {                               // the whole run, for what was missed
  if (asking) return false;
  asking = true;
  const t = performance.now();
  try {
    const lines = await radio.send('state');
    if (run) run.slow = Math.max(run.slow, Math.round(performance.now() - t));
    const first = lines.map(l => take(l, false)).find(Boolean);
    if (running() && first && first.id !== run.id) run.end = 'The app was closed on the radio';
    shown();
    return true;
  } catch {
    if (running()) { run.lost++; keep(); draw(); }
    return false;
  } finally { asking = false; }
}

async function press() {
  if (pressed) return;
  pressed = true;
  $('go').disabled = true;
  try {
    if (running()) { says('Stopping...'); await radio.send('stop'); return; }
    const id = ((run?.id || 0) % 9999) + 1;
    says('Starting...');
    for (let i = 0; ; i++) {                           // the same number again is never a second run
      try {
        const [answer] = await radio.send('run ' + id);
        if (answer === 'busy') { says('The radio is in the middle of a call. Try again.'); return; }
        break;
      } catch (e) { if (i === 2) throw e; }
    }
    if (run?.id !== id) run = fresh(id, run?.freq || 0);
    shown();
  } catch (e) { says('The radio did not answer: ' + e.message); }
  finally { pressed = false; $('go').disabled = false; }
}

radio.onMessage(line => { take(line, true); shown(); });
$('go').addEventListener('click', press);
(async () => {
  try {
    const text = await radio.load(), old = text ? JSON.parse(text) : null;
    if (old && old.v !== 1) throw new Error('another version');
    if (old) store = old;
    canSave = true;
    if (store.last?.calls) { run = store.last; if (!run.end) run.closed++; }   // the page went away in the middle
  } catch { /* what is there stays as it is */ }
  draw();
  for (let i = 0; i < 5 && !await state(); i++) says('Asking the radio again...');
  $('go').disabled = false;
  setInterval(() => { if (running() && !pressed) state(); }, 1500);
})();
