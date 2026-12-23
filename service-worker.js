const cacheName="paragon-trainer-v5";
const assets=["./","index.html","style.css","app.js?v=5","manifest.webmanifest"];
self.addEventListener("install",event=>event.waitUntil(caches.open(cacheName).then(cache=>cache.addAll(assets))));
self.addEventListener("activate",event=>event.waitUntil(caches.keys().then(keys=>Promise.all(keys.filter(key=>key!==cacheName).map(key=>caches.delete(key))))));
self.addEventListener("fetch",event=>{
  if(event.request.method!=="GET"||new URL(event.request.url).origin!==self.location.origin)return;
  event.respondWith(fetch(event.request).then(response=>{const copy=response.clone();caches.open(cacheName).then(cache=>cache.put(event.request,copy));return response;}).catch(()=>caches.match(event.request)));
});
