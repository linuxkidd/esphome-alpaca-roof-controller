// Embedded in the firmware via `web_server: js_include:` and loaded by ESPHome's own page on port 80.
// Adds a slim bar above the ESPHome UI linking to the Alpaca weather & safety setup page.
// The link goes to /alpaca-setup on this same web server, which the alpaca_dome component answers
// with a redirect to its own port (the alpaca_port substitution), so no port is hard-coded here.
(() => {
  const bar = document.createElement('div');
  bar.style.cssText = 'display:flex;justify-content:flex-end;padding:6px 16px 0;font:600 13px system-ui,sans-serif';
  const a = document.createElement('a');
  a.href = '/alpaca-setup';
  a.textContent = 'Weather & safety setup →';
  a.title = 'Alpaca weather / safety configuration';
  a.style.cssText = 'padding:4px 10px;border-radius:5px;background:#2f5fd0;color:#fff;text-decoration:none';
  bar.appendChild(a);
  const add = () => document.body.insertBefore(bar, document.body.firstChild);
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', add);
  else add();
})();
