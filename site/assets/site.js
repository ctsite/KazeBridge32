// SPDX-License-Identifier: GPL-3.0-or-later
// Project site: the language menu, and starting the demo over.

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
