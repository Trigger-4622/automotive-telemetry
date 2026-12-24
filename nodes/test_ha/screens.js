/* Pictures of the dashboard as a person sees it: run.py --screens. */
const {chromium} = require('playwright');
(async () => {
  const [url, token, refresh, dir] = process.argv.slice(2);
  const b = await chromium.launch();
  for (const [name, width, height] of [['phone', 412, 900], ['desktop', 1440, 900]]) {
    const c = await b.newContext({viewport: {width, height}, deviceScaleFactor: name === 'phone' ? 2 : 1.5, colorScheme: 'dark'});
    await c.addInitScript(([hassUrl, access_token, refresh_token]) => {
      localStorage.setItem('hassTokens', JSON.stringify({hassUrl, clientId: hassUrl + '/', expires: Date.now() + 1.7e6,
        refresh_token, access_token, token_type: 'Bearer', expires_in: 1800}));
      localStorage.setItem('dockedSidebar', '"always_hidden"');
    }, [url, token, refresh]);
    const p = await c.newPage();
    p.on('pageerror', e => { if (!/Transition was skipped/.test(String(e))) console.log('  page:', String(e).slice(0, 200)); });
    for (const v of ['car', 'drives', 'fuel', 'health']) {
      await p.goto(`${url}/the-car/${v}`, {waitUntil: 'domcontentloaded'});
      await p.waitForTimeout(v === 'car' ? 6000 : 3500);
      // The page scrolls inside itself: as high as its content for the picture.
      const h = await p.evaluate(() => {
        const deep = (r, s) => { for (const e of r.querySelectorAll('*')) { if (e.matches(s)) return e; if (e.shadowRoot) { const x = deep(e.shadowRoot, s); if (x) return x; } } return null; };
        const v = deep(document, 'hui-view, hui-sections-view');
        return v ? Math.ceil(v.scrollHeight) : 0;
      });
      await p.setViewportSize({width, height: Math.max(height, Math.min(4000, h + 130))});
      await p.waitForTimeout(1200);
      await p.screenshot({path: `${dir}/${name}_${v}.png`});
      await p.setViewportSize({width, height});
    }
    await c.close();
  }
  await b.close();
})().catch(e => { console.error(e); process.exit(1); });
