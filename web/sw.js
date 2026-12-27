// Lets the app work offline. Requests go to the network first and fall back to the cache.
// The latest firmware release is cached too, so badges can be updated offline.

const CACHE = 'cool-s-badge';
const scoped = (path) => new URL(path, registration.scope).pathname;

const cacheable = (request) => {
  const url = new URL(request.url);
  return request.method === 'GET' && url.origin === location.origin &&
    !url.pathname.startsWith(scoped('firmware/latest/'));
};

// Caches the latest release and removes older ones.
async function keepRelease(manifest) {
  const { files, loaders } = manifest?.release ?? {};
  if (!files) return;
  const cache = await caches.open(CACHE);
  const paths = [...Object.values(files), ...Object.values(loaders ?? {})];
  const wanted = new Set(paths.map((path) => new URL(path, registration.scope).href));
  for (const request of await cache.keys()) {
    const path = new URL(request.url).pathname;
    if (path.startsWith(scoped('firmware/release/')) && !wanted.has(request.url)) await cache.delete(request);
  }
  for (const url of wanted) {
    if (!(await cache.match(url))) await cache.add(url);
  }
}

async function refreshRelease() {
  try {
    const response = await fetch(new URL('firmware/manifest.json', registration.scope), { cache: 'no-cache' });
    if (!response.ok) return;
    await (await caches.open(CACHE)).put(response.url, response.clone());
    await keepRelease(await response.json());
  } catch {
    // offline, keep the cached release
  }
}

self.addEventListener('install', (event) => {
  // the page sends the other files it loaded, see main.js
  const start = ['./', 'index.html', 'menu.svg', 'icons/icon-192.png', 'icons/icon-512.png'];
  event.waitUntil(caches.open(CACHE).then((cache) => cache.addAll(start)).then(refreshRelease).then(() => self.skipWaiting()));
});

self.addEventListener('activate', (event) => event.waitUntil(self.clients.claim()));

async function fromNetwork(event) {
  const { request } = event;
  const cache = await caches.open(CACHE);
  try {
    // asks for changes every time, a mix of old and new files would not run
    const response = await fetch(request, { cache: 'no-cache' });
    if (response.ok) {
      await cache.put(request, response.clone());
      // update the cached release in the background
      if (new URL(request.url).pathname === scoped('firmware/manifest.json')) {
        event.waitUntil(response.clone().json().then(keepRelease).catch(() => {}));
      }
    }
    return response;
  } catch (error) {
    const cached = await cache.match(request, { ignoreSearch: true });
    if (cached) return cached;
    // open the app for any address when offline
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

// Caches the files loaded before this worker took over.
self.addEventListener('message', (event) => {
  if (event.data?.type !== 'cache' || !Array.isArray(event.data.urls)) return;
  const urls = event.data.urls.filter((url) => cacheable(new Request(url)));
  event.waitUntil(caches.open(CACHE).then((cache) => Promise.all(urls.map(async (url) => {
    if (await cache.match(url)) return;
    try {
      await cache.add(url);
    } catch {
      // ignore missing files
    }
  }))));
});
