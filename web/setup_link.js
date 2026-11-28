// Embedded in the firmware via `web_server: js_include:` and loaded by ESPHome's own page on port 80.
// Adds a slim bar above the ESPHome UI with a link to the Alpaca weather & safety setup page
// served on port 11111. If you change alpaca_dome's `port:` in alpaca_roof.yaml, change ALPACA_PORT too.
(() => {
  const ALPACA_PORT = 11111;
  const bar = document.createElement('div');
  bar.style.cssText = 'display:flex;justify-content:flex-end;padding:6px 16px 0;font:600 13px system-ui,sans-serif';
  const a = document.createElement('a');
  a.href = `${location.protocol}//${location.hostname}:${ALPACA_PORT}/setup`;
  a.textContent = 'Weather & safety setup →';
  a.title = 'Alpaca weather / safety configuration (port ' + ALPACA_PORT + ')';
  a.style.cssText = 'padding:4px 10px;border-radius:5px;background:#2f5fd0;color:#fff;text-decoration:none';
  bar.appendChild(a);
  const add = () => document.body.insertBefore(bar, document.body.firstChild);
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', add);
  else add();
})();
