// Shared HTML escaping and layout shell for admin-only report pages.

export const ADMIN_PAGE_STYLE = `
        :root{color-scheme:dark;--bg:#101312;--panel:#191e1c;--line:#39413d;--text:#edf0ed;--muted:#aeb7b1;--amber:#f3a43b;--red:#f18b72}
        *{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font:16px/1.55 system-ui,Segoe UI,sans-serif}
        main{max-width:1120px;margin:auto;padding:36px 24px 72px}h1,h2,h3{line-height:1.2}h1{font-size:clamp(1.8rem,4vw,2.7rem);margin:0 0 8px}h2{margin-top:32px}h3{color:var(--amber);margin:22px 0 8px}
        a{color:var(--amber)}.top{display:flex;justify-content:space-between;align-items:baseline;flex-wrap:wrap;gap:12px}.muted{color:var(--muted)}
        .nav{display:flex;gap:16px;flex-wrap:wrap;align-items:baseline}
        .card{background:var(--panel);border:1px solid var(--line);border-radius:10px;padding:18px;margin:16px 0}
        table{width:100%;border-collapse:collapse}th,td{text-align:left;vertical-align:top;border-bottom:1px solid var(--line);padding:12px 10px}th{color:var(--muted);font-size:.85rem;text-transform:uppercase}
        .failure{max-width:600px;overflow-wrap:anywhere}.summary-banner{border-left:4px solid var(--red);overflow-wrap:anywhere}.summary-text{font-size:1.08rem;margin:6px 0 0;font-weight:600}
        .tag{color:var(--amber);white-space:nowrap}.code{font-family:ui-monospace,Consolas,monospace;font-size:.92em;color:var(--text)}
        .details{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:12px}
        .details div{background:var(--panel);border:1px solid var(--line);padding:12px;border-radius:8px;overflow-wrap:anywhere}.details strong{display:block;color:var(--muted);font-size:.83rem;margin-bottom:2px}
        .stack-list{list-style:none;padding:0;margin:8px 0 0;display:grid;gap:10px}.stack-item{background:#131715;border:1px solid var(--line);border-radius:8px;padding:12px}
        details.pane{background:var(--panel);border:1px solid var(--line);border-radius:10px;margin:14px 0;padding:14px 18px}
        details.pane>summary{cursor:pointer;color:var(--amber);font-weight:600;font-size:1.02rem;list-style:revert}
        pre{white-space:pre-wrap;overflow-wrap:anywhere;overflow:auto;max-height:75vh;background:#0b0e0d;border:1px solid var(--line);border-radius:8px;padding:16px;margin:12px 0 0;font:13px/1.5 ui-monospace,Consolas,monospace}
        .log{border-left:3px solid var(--amber)}.error{color:var(--red)}
        .screenshots{display:grid;grid-template-columns:repeat(auto-fit,minmax(260px,1fr));gap:14px;margin-top:12px}
        .screenshot-card{background:#131715;border:1px solid var(--line);border-radius:8px;padding:10px}
        .screenshot-card img{display:block;width:100%;height:auto;border-radius:4px;margin-top:8px}
        @media(max-width:700px){main{padding:24px 12px 48px}table,tbody,tr,td{display:block}thead{display:none}td{border:0;padding:5px 10px}.card,details.pane{padding:12px}}
      `;

export function escapeHtml(value) {
    return String(value ?? "").replace(
        /[&<>"']/g,
        (character) =>
            ({
                "&": "&amp;",
                "<": "&lt;",
                ">": "&gt;",
                '"': "&quot;",
                "'": "&#39;",
            })[character],
    );
}

export function renderAdminPage({ title, content, status = 200, allowSameOriginImages = false }) {
    const csp = allowSameOriginImages
        ? "default-src 'none'; img-src 'self'; style-src 'unsafe-inline'; base-uri 'none'; frame-ancestors 'none'"
        : "default-src 'none'; style-src 'unsafe-inline'; base-uri 'none'; frame-ancestors 'none'";
    return new Response(
        `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>${escapeHtml(title)}</title><style>${ADMIN_PAGE_STYLE}</style></head><body><main>${content}</main></body></html>`,
        {
            status,
            headers: {
                "content-type": "text/html; charset=utf-8",
                "cache-control": "no-store, private",
                "content-security-policy": csp,
                "referrer-policy": "no-referrer",
                "x-content-type-options": "nosniff",
                "x-frame-options": "DENY",
            },
        },
    );
}
