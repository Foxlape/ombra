// Ombra's site: the backdrop, the hero folding into a bar, the drawers, the demo keys (Alt+F10 saves,
// Alt+F9 records, as the app does), the app gallery and the theme switch. No dependencies.
(() => {
  const d = document.documentElement;
  const reduceMotion = () => matchMedia('(prefers-reduced-motion: reduce)').matches;
  const store = (k, v) => { try { if (v === undefined) return localStorage.getItem(k); localStorage.setItem(k, v); } catch (_) {} return null; };

  // Backdrop: the strip's period is its image's aspect times the screen's height (CSS --p). Read the
  // real height rather than 100vh, which on a phone counts the hidden address bar.
  const screen = document.getElementById('screen');
  const size = () => screen.style.setProperty('--pw', `${screen.clientHeight * parseFloat(getComputedStyle(screen).getPropertyValue('--p'))}px`);
  size(); addEventListener('resize', size);

  // Buffer strip: older frames sit darker, the newest at "now".
  const strip = document.getElementById('strip');
  for (let i = 0; i < 10; i++) {
    const im = new Image(); im.src = `img/frames/f${String(5 + i * 2).padStart(2, '0')}.jpg`; im.alt = ''; im.loading = 'lazy';
    const k = i / 9; im.style.setProperty('--b', (0.35 + 0.65 * k).toFixed(3)); im.style.setProperty('--s', (0.3 + 0.7 * k).toFixed(3));
    strip.appendChild(im);
  }
  // Recording strip: seven filmed slots (bright from where the recording starts), three still to come.
  const rstrip = document.getElementById('rstrip');
  for (let i = 0; i < 10; i++) {
    if (i >= 7) { const f = document.createElement('div'); f.className = 'fut'; rstrip.appendChild(f); continue; }
    const im = new Image(); im.src = `img/frames/f${String(9 + i * 2).padStart(2, '0')}.jpg`; im.alt = ''; im.loading = 'lazy';
    const k = i >= 4 ? 1 : 0.35 + 0.1 * i; im.style.setProperty('--b', k.toFixed(3)); im.style.setProperty('--s', k.toFixed(3));
    rstrip.appendChild(im);
  }

  // Hero folds into the top bar: past a scroll threshold .docked flips and CSS transitions --p.
  const hero = document.getElementById('hero'), full = hero.querySelector('.full'), mini = hero.querySelector('.mini');
  let docked = null, queued = false;
  const measure = () => {
    hero.classList.add('fold');   // first: before it the bar isn't laid out
    hero.style.setProperty('--H1', full.offsetHeight + 'px'); hero.style.setProperty('--H2', mini.offsetHeight + 'px');
  };
  const apply = () => {
    queued = false;
    const want = scrollY > innerHeight * 0.16;
    if (want === docked) return;
    docked = want; hero.classList.toggle('docked', want); d.classList.toggle('docked', want);
    full.inert = want; mini.inert = !want;
  };
  addEventListener('scroll', () => { if (!queued) { queued = true; requestAnimationFrame(apply); } }, { passive: true });
  addEventListener('resize', () => { measure(); apply(); });
  measure(); apply();
  document.fonts.ready.then(measure);

  // Drawers slide out of the frame the first time they come into view, or when focus moves into one.
  // Not an IntersectionObserver: a parked drawer sits translated outside main's overflow clip, so its
  // clipped rect is empty and never intersects. Only its vertical position decides.
  let parked = [...document.querySelectorAll('.drawer')];
  const reveal = () => {
    parked = parked.filter(s => s.getBoundingClientRect().top > innerHeight * 0.88 || !s.classList.add('in'));
    if (!parked.length) removeEventListener('scroll', reveal);
  };
  addEventListener('scroll', reveal, { passive: true });
  addEventListener('load', reveal);
  document.addEventListener('focusin', e => { const s = e.target.closest('.drawer'); if (s) s.classList.add('in'); });

  // Save: Alt+F10 on the page or a click on the keycaps (a running Ombra can take Alt+F10 first,
  // which is why the caps are buttons). The toast names the footage next to the keys pressed: the
  // hero's backdrop or the strips' clip; a key press takes the strips' when one is on screen.
  const toast = document.getElementById('toast'), tTitle = toast.querySelector('b'), tDetail = toast.querySelector('span');
  let hideT = 0;
  const showToast = (title, detail, rec) => {
    tTitle.textContent = title; tDetail.textContent = detail; tDetail.hidden = !detail;
    toast.classList.toggle('rec', !!rec);
    toast.classList.remove('show'); void toast.offsetWidth; toast.classList.add('show');
    clearTimeout(hideT); hideT = setTimeout(() => toast.classList.remove('show'), 3300);
  };
  const press = sel => document.querySelectorAll(sel).forEach(k => { k.classList.add('down'); setTimeout(() => k.classList.remove('down'), 140); });
  const onScreen = el => { const r = el.getBoundingClientRect(); return r.bottom > 0 && r.top < innerHeight && r.width > 0; };
  const save = keys => {
    const [heroKeys, bufKeys] = document.querySelectorAll('[data-keys]');
    keys = keys || (onScreen(strip) || onScreen(rstrip) ? bufKeys : heroKeys);
    showToast('Clip saved', `Last ${keys.dataset.last} · ${keys.dataset.game}`);
    strip.classList.remove('flash'); void strip.offsetWidth; strip.classList.add('flash');
    press('[data-keys]');
  };
  // Alt+F9 starts a recording that reaches 30 s back and stops it.
  const recSec = document.getElementById('record');
  let recFrom = 0;
  const record = () => {
    press('[data-rkeys]');
    if (!recFrom) { recFrom = performance.now(); recSec.classList.add('live'); showToast('Recording started', '', true); return; }
    const s = Math.round((performance.now() - recFrom) / 1000) + 30, m = Math.floor(s / 60);
    recFrom = 0; recSec.classList.remove('live');
    showToast('Recording saved', m ? `${m} min${s % 60 ? ` ${s % 60} s` : ''}` : `${s} s`, true);
  };
  document.addEventListener('click', e => {
    const k = e.target.closest('[data-save]'); if (k) save(k.closest('[data-keys]'));
    if (e.target.closest('[data-record]')) record();
    if (e.target.closest('[data-top]')) { e.preventDefault(); scrollTo({ top: 0, behavior: 'smooth' }); }
  });
  addEventListener('keydown', e => {
    if (!e.altKey) return;
    if (e.key === 'F10') { e.preventDefault(); save(); }
    if (e.key === 'F9') { e.preventDefault(); record(); }
  });

  // The scrollbar's width, where it takes room: the frame's right band gives it up (--ftr).
  const sbw = () => d.style.setProperty('--sbw', `${innerWidth - d.clientWidth}px`);
  sbw(); addEventListener('resize', sbw);

  // Phone: "Send to my PC" shares the link (mail, chat, notes); without the Web Share API it copies it.
  document.addEventListener('click', async e => {
    const b = e.target.closest('[data-send]');
    if (!b) return;
    const url = 'https://zyrecx.github.io/ombra/';
    try {
      if (navigator.share) await navigator.share({ title: 'Ombra: instant replay and recording for Windows', url });
      else { await navigator.clipboard.writeText(url); b.dataset.done = '1'; }
    } catch (_) {}
  });
  document.addEventListener('click', async e => {
    const b = e.target.closest('[data-copy]');
    if (!b) return;
    try {
      await navigator.clipboard.writeText(b.dataset.copy);
      clearTimeout(b._t); b.textContent = 'Copied';
      b._t = setTimeout(() => { b.textContent = 'Copy'; }, 1600);
    } catch (_) {}
  });

  // Backdrop pause, in both tool pills. Reduced motion only starts the backdrop paused; every other
  // animation runs regardless. The pick is remembered.
  const icon = paused => paused ? '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M5 3.2v9.6L12.8 8z" fill="currentColor"/></svg>'
    : '<svg viewBox="0 0 16 16" aria-hidden="true"><rect x="4" y="3" width="2.6" height="10" rx="0.8" fill="currentColor"/><rect x="9.4" y="3" width="2.6" height="10" rx="0.8" fill="currentColor"/></svg>';
  const sync = () => { const p = d.classList.contains('bg-paused');
    document.querySelectorAll('[data-bg-pause]').forEach(b => { b.innerHTML = icon(p); b.setAttribute('aria-label', p ? 'Play background motion' : 'Pause background motion'); }); };
  document.querySelectorAll('.tools').forEach(t => t.insertAdjacentHTML('afterbegin', '<button data-bg-pause></button>'));
  const bg = store('ombra-bg');
  d.classList.toggle('bg-paused', bg ? bg === 'paused' : reduceMotion());
  sync();
  document.addEventListener('click', e => {
    if (!e.target.closest('[data-bg-pause]')) return;
    d.classList.toggle('bg-paused'); sync(); store('ombra-bg', d.classList.contains('bg-paused') ? 'paused' : 'playing');
  });

  // Theme: follows the system until the visitor picks one; the pick is remembered. The new theme opens
  // out of the button as a circle, under reduced motion too: a reveal in place, nothing moves.
  const mq = matchMedia('(prefers-color-scheme: light)');
  let chosen = store('ombra-theme');
  mq.addEventListener('change', () => { if (!chosen) d.dataset.theme = mq.matches ? 'light' : 'dark'; });
  document.addEventListener('click', e => {
    const btn = e.target.closest('[data-theme-toggle]');
    if (!btn) return;
    const next = d.dataset.theme === 'dark' ? 'light' : 'dark';
    chosen = next; store('ombra-theme', next);
    const set = () => { d.dataset.theme = next; };
    if (!document.startViewTransition) return set();
    const b = btn.getBoundingClientRect(), x = b.left + b.width / 2, y = b.top + b.height / 2;
    const r = Math.hypot(Math.max(x, innerWidth - x), Math.max(y, innerHeight - y));
    document.startViewTransition(set).ready.then(() => d.animate(
      { clipPath: [`circle(0 at ${x}px ${y}px)`, `circle(${r}px at ${x}px ${y}px)`] },
      { duration: 600, easing: 'cubic-bezier(0.2, 0.8, 0.2, 1)', pseudoElement: '::view-transition-new(root)' }));
  });

  // The app gallery: a horizontal scroller that snaps one screen at a time (trackpad, Shift+wheel,
  // touch, arrow keys, the arrows and dots); the vertical wheel stays the page's. The slide nearest
  // the track's centre is the current one.
  const sec = document.getElementById('app'), track = sec.querySelector('.track'), slides = [...sec.querySelectorAll('.slide')];
  const dots = [...sec.querySelectorAll('.dots button')], prev = sec.querySelector('.prev'), next = sec.querySelector('.next');
  const gTitle = sec.querySelector('.g-title'), gCap = sec.querySelector('.g-cap');
  let cur = 0;
  const show = i => {
    if (i === cur) return; cur = i;
    slides.forEach((s, j) => s.classList.toggle('on', j === i));
    dots.forEach((b, j) => { b.classList.toggle('on', j === i); if (j === i) b.setAttribute('aria-current', 'true'); else b.removeAttribute('aria-current'); });
    gTitle.textContent = slides[i].dataset.title; gCap.textContent = slides[i].dataset.cap;
    prev.disabled = i === 0; next.disabled = i === slides.length - 1;
  };
  const nearest = () => { const m = track.getBoundingClientRect(), mid = m.left + m.width / 2;
    let best = 0, bd = Infinity;
    slides.forEach((s, j) => { const r = s.getBoundingClientRect(), dd = Math.abs(r.left + r.width / 2 - mid); if (dd < bd) { bd = dd; best = j; } });
    return best; };
  const go = (i, instant) => { i = Math.max(0, Math.min(slides.length - 1, i)); show(i);
    const s = slides[i]; track.scrollTo({ left: s.offsetLeft - (track.clientWidth - s.offsetWidth) / 2, behavior: instant ? 'auto' : 'smooth' }); };
  let gq = false;
  track.addEventListener('scroll', () => { if (!gq) { gq = true; requestAnimationFrame(() => { gq = false; show(nearest()); }); } }, { passive: true });
  prev.addEventListener('click', () => go(cur - 1));
  next.addEventListener('click', () => go(cur + 1));
  dots.forEach((b, i) => b.addEventListener('click', () => go(i)));
  slides.forEach((s, i) => s.addEventListener('click', () => { if (i !== cur) go(i); }));
  track.addEventListener('keydown', e => { if (e.key === 'ArrowRight' || e.key === 'ArrowLeft') { e.preventDefault(); go(cur + (e.key === 'ArrowRight' ? 1 : -1)); } });
  addEventListener('resize', () => go(cur, true));
})();
