// SPDX-License-Identifier: GPL-3.0-or-later
// Project site: the language menu, the repository link's counts, starting
// the demo over, and what is counted once a visitor allowed analytics.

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

// The demo keeps its pretend bridge in the frame's memory, so loading the
// frame again starts it over.
for (const b of document.querySelectorAll('[data-demo-reset]')) {
  const frame = b.closest('.demo') && b.closest('.demo').querySelector('iframe');
  if (frame) b.addEventListener('click', () => { frame.src = frame.src.split('#')[0]; });
}

// Which kind of place a link that leaves the site goes to, and which shop
// listing or app it is. Never the address.
const PROJECT = 'https://github.com/ctsite/KazeBridge32';
function linkKind(a) {
  if (a.matches('.store')) {
    const icon = a.closest('li').querySelector('.app-ico img');
    return { target: 'store', item: icon ? icon.src.replace(/^.*\/|\.png.*$/g, '') : '' };
  }
  const shop = a.closest('.shop');
  if (shop) return { target: 'shop', item: String([...shop.querySelectorAll('a')].indexOf(a) + 1) };
  if (a.hostname === 'tasict.bobaboba.me') return { target: 'boba' };
  if (a.hostname === 'paypal.me') return { target: 'paypal' };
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
