// SPDX-License-Identifier: GPL-3.0-or-later
// The question about Google Analytics, and everything that follows a yes.
// Until a visitor chooses Allow, nothing is loaded from Google, no cookie is
// set and window.kbTrack, which the other scripts report events to, doesn't
// exist. The privacy page (pv_* in i18n/site.json) lists what is recorded:
// a new event goes there in the same change.
(() => {
  const own = document.currentScript.dataset;
  // The site's own address only: not a preview, a fork or a saved copy.
  if (location.hostname !== own.host) return;
  const ID = own.id;
  const KEY = 'kb-analytics';
  let answer = null; // 'granted', 'denied' or null
  let loaded = false;
  let viewed = false; // this page's view has been reported
  try { answer = localStorage.getItem(KEY); } catch (e) { /* storage blocked: asked on every page */ }

  function remember(value) {
    answer = value;
    try {
      if (value) localStorage.setItem(KEY, value);
      else localStorage.removeItem(KEY);
    } catch (e) { /* storage blocked: this page only */ }
  }

  function start() {
    window['ga-disable-' + ID] = false;
    window.dataLayer = window.dataLayer || [];
    // gtag.js reads the arguments object itself, so this can't be an arrow function.
    window.gtag = window.gtag || function () { window.dataLayer.push(arguments); };
    if (loaded) window.gtag('consent', 'update', { analytics_storage: 'granted' });
    else {
      loaded = true;
      window.gtag('consent', 'default', {
        analytics_storage: 'granted', ad_storage: 'denied', ad_user_data: 'denied', ad_personalization: 'denied',
      });
      // Cookies for this host alone, not for every site on the domain, so that
      // stop() can delete them. gtag.js takes settings only before 'js'; after
      // it, or among config's values, they go unnoticed. So do the language
      // and the kind of page, which therefore go with every event by name.
      window.gtag('set', {
        cookie_domain: own.host, allow_google_signals: false, allow_ad_personalization_signals: false, send_page_view: false,
      });
      window.gtag('js', new Date());
      window.gtag('config', ID);
      const s = document.createElement('script');
      s.async = true;
      s.src = 'https://www.googletagmanager.com/gtag/js?id=' + ID;
      document.head.append(s);
    }
    window.kbTrack = (name, params) => window.gtag('event', name, { site_lang: own.lang, page_type: own.page, ...params });
    if (!viewed) window.kbTrack('page_view');
    viewed = true;
  }

  // A changed mind: what is loaded stops sending, and its cookies go.
  function stop() {
    delete window.kbTrack;
    window['ga-disable-' + ID] = true;
    if (loaded) window.gtag('consent', 'update', { analytics_storage: 'denied' });
    for (const c of document.cookie.split('; ')) {
      const name = c.split('=')[0];
      if (/^_ga(_|$)/.test(name)) document.cookie = name + '=; Max-Age=0; path=/; domain=' + own.host;
    }
  }

  // The bar covers the bottom of the window, so the page gets that much more
  // room at its end: everything can still be scrolled above it.
  const root = document.documentElement;
  let bar = null;
  const size = new ResizeObserver(() => {
    if (bar) root.style.setProperty('--consent', (window.innerHeight - bar.getBoundingClientRect().top) + 'px');
  });
  let opener = null; // the Analytics settings button that brought the bar back
  function hide() {
    if (!bar) return;
    size.disconnect();
    bar.remove();
    bar = null;
    root.classList.remove('asks');
    root.style.removeProperty('--consent');
    if (opener) opener.focus();
    opener = null;
  }
  function show() {
    if (bar) return;
    const copy = document.getElementById('consent-bar').content.cloneNode(true);
    bar = copy.firstElementChild;
    document.querySelector('.skip').after(copy);
    root.classList.add('asks');
    size.observe(bar);
    bar.addEventListener('click', (e) => {
      const b = e.target.closest('[data-consent]');
      if (!b) return;
      remember(b.dataset.consent);
      if (answer === 'granted') start();
      hide();
    });
  }

  // The answer as it is stored now: it may have changed in another tab, or
  // while this page waited in the back/forward cache.
  function follow() {
    let now = null;
    try { now = localStorage.getItem(KEY); } catch (e) { return; }
    if (now === answer) return;
    answer = now;
    opener = null;
    if (answer === 'granted') {
      hide();
      start();
      return;
    }
    stop();
    if (answer === 'denied') hide();
    else show();
  }
  window.addEventListener('storage', (e) => { if (e.key === KEY || e.key === null) follow(); });
  window.addEventListener('pageshow', (e) => { if (e.persisted) follow(); });

  if (answer === 'granted') start();
  else if (answer !== 'denied') show();
  for (const b of document.querySelectorAll('[data-consent-reset]')) {
    b.hidden = false;
    b.addEventListener('click', () => {
      stop();
      remember(null);
      show();
      opener = b;
      bar.querySelector('button').focus();
    });
  }
})();
