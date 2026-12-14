// Lets the installed app work without a network
// Requests go to the network first, so a new version of the site is used as
// soon as it can be fetched, and the cached copy is used only when offline. The release named in
// firmware/manifest.json is kept too, so the app can update a badge offline. Only that one
// release is kept, and neither the development build nor older releases are stored.

const CACHE = 'cool-s-badge';
const scoped = (path) => new URL(path, registration.scope).pathname;

const cacheable = (request) => {
  const url = new URL(request.url);
  return request.method === 'GET' && url.origin === location.origin &&
    !url.pathname.startsWith(scoped('firmware/latest/'));
};

// Keeps the release the manifest names, and only that one.
async function keepRelease(manifest) {
  const file = manifest?.release?.file;
  if (!file) return;
  const cache = await caches.open(CACHE);
  const wanted = new URL(file, registration.scope).href;
  for (const request of await cache.keys()) {
    const path = new URL(request.url).pathname;
    if (path.startsWith(scoped('firmware/release/')) && request.url !== wanted) await cache.delete(request);
  }
  if (!(await cache.match(wanted))) await cache.add(wanted);
}

async function refreshRelease() {
  try {
    const response = await fetch(new URL('firmware/manifest.json', registration.scope), { cache: 'no-cache' });
    if (!response.ok) return;
    await (await caches.open(CACHE)).put(response.url, response.clone());
    await keepRelease(await response.json());
  } catch {
    // offline, so the copy from before stays
  }
}

self.addEventListener('install', (event) => {
  // the page sends what it loaded, see main.js; these it may not have needed yet
  const start = ['./', 'index.html', 'menu.svg', 'icons/icon-192.png', 'icons/icon-512.png'];
  event.waitUntil(caches.open(CACHE).then((cache) => cache.addAll(start)).then(refreshRelease).then(() => self.skipWaiting()));
});

self.addEventListener('activate', (event) => event.waitUntil(self.clients.claim()));

async function fromNetwork(event) {
  const { request } = event;
  const cache = await caches.open(CACHE);
  try {
    const response = await fetch(request);
    if (response.ok) {
      await cache.put(request, response.clone());
      // a new release replaces the stored one, in the background
      if (new URL(request.url).pathname === scoped('firmware/manifest.json')) {
        event.waitUntil(response.clone().json().then(keepRelease).catch(() => {}));
      }
    }
    return response;
  } catch (error) {
    const cached = await cache.match(request, { ignoreSearch: true });
    if (cached) return cached;
    // pages opened offline at another address of the site get the app
    if (request.mode === 'navigate') {
      const page = await cache.match('index.html');
      if (page) return page;
    }
    throw error;
  }
}

self.addEventListener('fetch', (event) => {
  if (cacheable(event.request)) event.respondWith(fromNetwork(event));
});

// The files the page loaded before this worker took over, so the first visit already works offline.
self.addEventListener('message', (event) => {
  if (event.data?.type !== 'cache' || !Array.isArray(event.data.urls)) return;
  const urls = event.data.urls.filter((url) => cacheable(new Request(url)));
  event.waitUntil(caches.open(CACHE).then((cache) => Promise.all(urls.map(async (url) => {
    if (await cache.match(url)) return;
    try {
      await cache.add(url);
    } catch {
      // one missing file does not stop the others
    }
  }))));
});
