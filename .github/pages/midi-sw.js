// Keeps midi.html — the window that links a MIDI controller to a pixfrog —
// usable where there is no Internet, once it has been opened somewhere there
// is. The site's own copy first; the one kept here when it does not come.
const PAGE = 'midi.html';

self.addEventListener('install', (e) => {
  self.skipWaiting();
  e.waitUntil(caches.open('midi').then((c) => c.add(new Request(PAGE, { cache: 'reload' }))));
});
self.addEventListener('activate', (e) => e.waitUntil(self.clients.claim()));

self.addEventListener('fetch', (e) => {
  if (e.request.mode !== 'navigate') return;
  const fresh = fetch(e.request).then(async (r) => {
    if (r.ok) await (await caches.open('midi')).put(PAGE, r.clone());
    return r;
  });
  const kept = (after) => new Promise((go) => setTimeout(go, after)).then(() => caches.match(PAGE));
  // A lighting network may swallow the request rather than refuse it.
  e.respondWith(Promise.race([fresh, kept(3000).then((r) => r || fresh)]).catch(() => kept(0)));
  e.waitUntil(fresh.catch(() => {}));
});
