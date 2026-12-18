// Plain static server for flasher/ (Node built-ins only, no download). Web Serial works on http://localhost.
//   node tools/serve-flasher.mjs [port]      default port 8765, address 127.0.0.1
import http from "node:http";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "flasher");
const port = Number(process.argv[2] || 8765);
const host = process.env.FLASHER_HOST || "127.0.0.1";
const types = { ".html": "text/html; charset=utf-8", ".js": "text/javascript", ".json": "application/json", ".txt": "text/plain; charset=utf-8", ".bin": "application/octet-stream" };

http.createServer((req, res) => {
  let rel = decodeURIComponent(new URL(req.url, "http://x").pathname);
  if (rel.endsWith("/")) rel += "index.html";
  const file = path.join(root, rel);
  if (!file.startsWith(root + path.sep)) { res.writeHead(403).end(); return; }
  fs.readFile(file, (err, data) => {
    if (err) { res.writeHead(404).end("not found"); return; }
    res.writeHead(200, { "Content-Type": types[path.extname(file)] || "application/octet-stream", "Cache-Control": "no-store" });
    res.end(data);
  });
}).listen(port, host, () => console.log(`HoopLoop Stick installer: http://localhost:${port}/  (Ctrl+C to stop)`));
