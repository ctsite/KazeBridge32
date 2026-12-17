// SPDX-License-Identifier: GPL-3.0-or-later
// Project site: the language menu, the repository link's counts, and
// starting the demo over.

// Remember an explicit language choice, so the English pages stop sending
// this visitor to their browser's language.
for (const a of document.querySelectorAll('a[hreflang]')) {
  a.addEventListener('click', () => {
    try { localStorage.setItem('lang', a.hreflang); } catch (e) { /* storage blocked: not remembered */ }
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
