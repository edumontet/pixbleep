// Service worker du site PixBleep (GitHub Pages) : le lanceur et la démo
// s'ouvrent même sans connexion. Réseau d'abord (pour avoir la dernière
// version), copie locale si le réseau ne répond pas en 3 s.
const CACHE = 'pixbleep-v3';
const FILES = ['./', './index.html', './manifest.webmanifest', './demo/', './demo/index.html',
  './demo/icon.png', './app/', './app/index.html', './app/icon.png', './app/apple-touch-icon.png', './demo/apple-touch-icon.png', './icons/icon-32.png', './icons/icon-180.png', './icons/icon-192.png', './icons/icon-512.png'];
self.addEventListener('install', e => {
  e.waitUntil(caches.open(CACHE).then(c => Promise.all(FILES.map(f => c.add(f).catch(() => {})))).then(() => self.skipWaiting()));
});
self.addEventListener('activate', e => {
  e.waitUntil(caches.keys().then(k => Promise.all(k.filter(n => n !== CACHE).map(n => caches.delete(n)))).then(() => self.clients.claim()));
});
self.addEventListener('fetch', e => {
  const u = new URL(e.request.url);
  if (e.request.method !== 'GET' || u.origin !== location.origin || u.pathname.includes('/firmware/')) return;
  e.respondWith((async () => {
    const c = await caches.open(CACHE);
    try {
      // cache: 'no-cache' : on ne prend jamais la copie du navigateur (GitHub la garde 10 min)
      const r = await Promise.race([fetch(e.request, {cache: 'no-cache'}), new Promise((_, rej) => setTimeout(() => rej(new Error('lent')), 6000))]);
      if (r.ok) c.put(e.request, r.clone());
      return r;
    } catch (err) {
      return (await c.match(e.request, {ignoreSearch: true})) || (e.request.mode === 'navigate' && await c.match('./')) || Response.error();
    }
  })());
});
