import {readdirSync} from "node:fs";

// Only the generated page and its content-addressed assets are public.
const page = Bun.file("public/index.html");
const files = new Map([["/", page], ["/index.html", page], ["/CNAME", Bun.file("public/CNAME")]]);
for (const name of readdirSync("public/assets")) {
  files.set("/assets/" + name, Bun.file("public/assets/" + name));
}

Bun.serve({
  hostname: "0.0.0.0",
  port: 10666,
  fetch(request) {
    if (request.method !== "GET" && request.method !== "HEAD") {
      return new Response(null, {status: 405, headers: {Allow: "GET, HEAD"}});
    }
    const path = new URL(request.url).pathname;
    const file = files.get(path);
    if (!file) return new Response(null, {status: 404});
    return new Response(file, {headers: {
      "Cache-Control": path.startsWith("/assets/") ? "public, max-age=31536000, immutable" : "no-cache",
    }});
  },
});
