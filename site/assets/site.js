// SPDX-License-Identifier: GPL-3.0-or-later
// Project site: the language menu, the repository link's counts, the film and
// its loops, opening a brand, starting the demo over, and what is counted once
// a visitor allowed analytics.

// Does nothing unless analytics.js has a yes. Every event is on the privacy
// page (pv_site_ga in i18n/site.json).
function track(name, params) {
  if (window.kbTrack) window.kbTrack(name, params);
}

// Remember an explicit language choice, so the English pages stop sending
// this visitor to their browser's language.
for (const a of document.querySelectorAll('a[hreflang]')) {
  a.addEventListener('click', () => {
    try { localStorage.setItem('lang', a.hreflang); } catch (e) { /* storage blocked: not remembered */ }
    if (a.lang !== document.documentElement.lang) track('lang_switch', { to_lang: a.lang });
  });
}

// Close the language menu on a click elsewhere or on Escape.
const langMenu = document.querySelector('.lang');
if (langMenu) {
  document.addEventListener('click', (e) => {
    if (langMenu.open && !langMenu.contains(e.target)) langMenu.open = false;
  });
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && langMenu.open) {
      langMenu.open = false;
      langMenu.querySelector('summary').focus();
    }
  });
}

// The film: the player takes the place of its first picture, in the shape
// that fits the screen. Without this the link opens the video itself.
for (const a of document.querySelectorAll('.film-play')) {
  a.addEventListener('click', (e) => {
    if (e.metaKey || e.ctrlKey || e.shiftKey) return;
    e.preventDefault();
    const tall = matchMedia('(max-width: 640px)').matches;
    const v = document.createElement('video');
    v.src = tall ? a.dataset.tall : a.dataset.wide;
    v.width = tall ? 864 : 1600;
    v.height = tall ? 1080 : 900;
    v.controls = v.playsInline = true;
    v.poster = a.querySelector('img').currentSrc;
    v.setAttribute('aria-label', a.dataset.title);
    a.parentNode.classList.add('playing');
    a.replaceWith(v);
    v.focus({ preventScroll: true });
    v.play().catch(() => { /* the controls are there to start it */ });
  });
}

// The silent loops play while they are in view, unless the visitor paused
// them or asked for less motion; the button starts them all the same.
const still = matchMedia('(prefers-reduced-motion: reduce)');
for (const box of document.querySelectorAll('.loop')) {
  const v = box.querySelector('video');
  const b = box.querySelector('button');
  let wanted = !still.matches, seen = false;
  const show = () => {
    box.classList.toggle('paused', v.paused);
    b.setAttribute('aria-label', v.paused ? b.dataset.play : b.dataset.pause);
  };
  const run = () => {
    if (wanted && seen) v.play().catch(show);
    else v.pause();
  };
  v.addEventListener('play', show);
  v.addEventListener('pause', show);
  b.addEventListener('click', () => { wanted = v.paused; seen = true; run(); });
  still.addEventListener('change', () => { wanted = !still.matches; run(); });
  b.hidden = false;
  show();
  new IntersectionObserver((es) => { seen = es[es.length - 1].isIntersecting; run(); }, { threshold: 0.35 }).observe(v);
}

// A link to an app's row opens the brand it is under first.
function reveal() {
  let el = null;
  try { el = document.getElementById(decodeURIComponent(location.hash.slice(1))); } catch (e) { /* not an id */ }
  const d = el && el.closest('details');
  if (!d || d.open) return;
  d.open = true;
  el.scrollIntoView();
}
addEventListener('hashchange', reveal);
for (const a of document.querySelectorAll('.app-icons a')) {
  // The same app again after its brand was closed: the address stays as it is.
  a.addEventListener('click', () => { if (a.hash === location.hash) reveal(); });
}
reveal();

// The demo keeps its pretend bridge in the frame's memory, so loading the
// frame again starts it over.
for (const b of document.querySelectorAll('[data-demo-reset]')) {
  const frame = b.closest('.demo') && b.closest('.demo').querySelector('iframe');
  if (frame) b.addEventListener('click', () => { frame.src = frame.src.split('#')[0]; });
}

// Which kind of place a link that leaves the site goes to, and which shop
// listing, app or other project of the author it is. Never the address.
const PROJECT = 'https://github.com/ctsite/KazeBridge32';
const FAMILY = new Map([['namibridge32.ctsite.cc', 'namibridge32'], ['zigrouter.ctsite.cc', 'zigrouter']]);
function linkKind(a) {
  if (a.matches('.store')) {
    const icon = a.closest('li').querySelector('.app-ico img');
    return { target: 'store', item: icon ? icon.src.replace(/^.*\/|\.png.*$/g, '') : '' };
  }
  if (a.closest('.shop')) return { target: 'shop', item: String([...document.querySelectorAll('.shop a')].indexOf(a) + 1) };
  if (a.hostname === 'tasict.bobaboba.me') return { target: 'boba' };
  if (a.hostname === 'paypal.me') return { target: 'paypal' };
  if (FAMILY.has(a.hostname)) return { target: 'family', item: FAMILY.get(a.hostname) };
  if (!a.href.startsWith(PROJECT)) return null;
  const path = a.href.slice(PROJECT.length);
  if (/^\/releases/.test(path)) return { target: 'releases' };
  if (/^\/issues/.test(path)) return { target: 'issues' };
  if (/^\/(blob|tree)\/[^/]+\/docs/.test(path)) return { target: 'docs' };
  return { target: 'github' };
}
for (const type of ['click', 'auxclick']) {
  document.addEventListener(type, (e) => {
    const a = e.button < 2 && e.target.closest('a[href]');
    if (!a) return;
    const app = /^#app-(.+)$/.exec(a.getAttribute('href'));
    if (app) return track('app_pick', { app: app[1] });
    const kind = linkKind(a);
    if (kind) track('link_click', kind);
  });
}

// That somebody tried the demo, once a visit to the page, not what they did.
for (const frame of document.querySelectorAll('.demo iframe')) {
  let used = false;
  const watch = () => {
    if (!used) frame.contentWindow.addEventListener('pointerdown', () => {
      if (!used) track('demo_use');
      used = true;
    });
  };
  frame.addEventListener('load', watch);
  watch();
}

// The repository link's stars and forks, from GitHub's API once a session.
// A count of zero stays hidden, and on any failure the link goes without.
const repo = document.querySelector('[data-gh]');
if (repo) {
  const count = (n) => n < 1000 ? String(n) : (n / 1000).toFixed(n < 10000 ? 1 : 0).replace(/\.0$/, '') + 'k';
  const show = (facts) => {
    for (const key of ['stars', 'forks']) {
      const el = repo.querySelector('[data-gh-' + key + ']');
      if (el && facts[key] > 0) {
        el.lastChild.textContent = count(facts[key]);
        el.hidden = false;
      }
    }
  };
  let cached = null;
  try { cached = JSON.parse(sessionStorage.getItem('gh')); } catch (e) { /* storage blocked: ask again */ }
  if (cached) show(cached);
  else {
    fetch('https://api.github.com/repos/' + repo.dataset.gh)
      .then((r) => (r.ok ? r.json() : Promise.reject(r.status)))
      .then((j) => {
        const facts = { stars: j.stargazers_count, forks: j.forks_count };
        try { sessionStorage.setItem('gh', JSON.stringify(facts)); } catch (e) { /* not kept */ }
        show(facts);
      })
      .catch(() => { /* offline or rate limited: no counts */ });
  }
}
