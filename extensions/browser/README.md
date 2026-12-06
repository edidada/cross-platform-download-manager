# CPDM browser extension

The extension never opens a control port of its own. It talks to the
`cpdm-native-host` executable over Chrome/Firefox native messaging, and the host
forwards authenticated JSON-RPC requests to a loopback CPDM daemon.

## Build the pieces

```bash
cmake --build build --target cpdm cpdm-native-host
```

The native host is produced next to the other binaries (`cpdm-native-host` or
`cpdm-native-host.exe`).

## Install — Chrome / Edge (MV3)

1. Start the daemon and note the printed token:

   ```bash
   cpdm daemon --data-dir ./cpdm-data
   ```

2. Open `chrome://extensions`, enable **Developer mode**, click **Load
   unpacked** and select `extensions/browser/chromium`.
3. Copy the extension ID shown on the card.
4. Register the native host:

   ```powershell
   # Windows PowerShell
   ./extensions/browser/install-native-host.ps1 -ExtensionId <EXTENSION_ID>
   ```

   ```bash
   # Linux / macOS
   ./extensions/browser/install-native-host.sh <EXTENSION_ID> ./build/cpdm-native-host
   ```

5. Open the extension **Settings**, set the JSON-RPC endpoint
   (`http://127.0.0.1:6800/jsonrpc`) and the token, then click **Test
   connection**.
6. Use the toolbar popup or right-click a link → **Download with CPDM**.

## Install — Firefox

Firefox uses the same host. Load `extensions/browser/firefox` as a temporary
add-on (or sign it), then register `com.cpdm.host` with `allowed_extensions:
["cpdm@local"]` (the install script above writes both Chrome and Firefox
manifests).

## Security notes

- The RPC daemon binds loopback and requires the bearer token; the extension
  stores the token in `chrome.storage.local`.
- The native host manifest restricts access to the installed extension ID.
- Cookies are not passed implicitly. A future version will ask for explicit
  per-site authorization before forwarding cookies; the current UI only sends
  the URL and standard download options.
- `cpdm-native-host` reads `CPDM_RPC_URL` / `CPDM_RPC_TOKEN` when a message does
  not include an endpoint or token.

## Message protocol

The host uses the standard 32-bit little-endian length prefix. Requests look
like:

```json
{
  "method": "cpdm.add",
  "params": {"url": "https://example.com/file.zip", "options": {"maxSegments": 8}},
  "rpcUrl": "http://127.0.0.1:6800/jsonrpc",
  "token": "..."
}
```

Responses are `{"ok": true, "result": ...}` or
`{"ok": false, "error": {"code": "...", "message": "..."}}`.
`cpdm.ping` returns the host version and does not contact the daemon.
