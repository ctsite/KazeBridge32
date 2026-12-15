// SPDX-License-Identifier: GPL-3.0-or-later
// Project site: the language menu.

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
