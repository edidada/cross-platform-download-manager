#!/usr/bin/env bash
# Installs Chrome/Chromium/Edge and Firefox native messaging manifests for CPDM.
#
# Usage: ./install-native-host.sh <extension-id> [path-to-cpdm-native-host]
set -euo pipefail

if [ "$#" -lt 1 ]; then
  echo "usage: $0 <chrome-extension-id> [path-to-cpdm-native-host]" >&2
  exit 2
fi

EXTENSION_ID="$1"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
HOST_PATH="${2:-$SCRIPT_DIR/../../build/cpdm-native-host}"

if [ ! -x "$HOST_PATH" ]; then
  echo "native host executable not found or not executable: $HOST_PATH" >&2
  exit 1
fi
HOST_PATH="$(cd "$(dirname "$HOST_PATH")" && pwd)/$(basename "$HOST_PATH")"

write_chrome_manifest() {
  local directory="$1"
  mkdir -p "$directory"
  cat > "$directory/com.cpdm.host.json" <<EOF
{
  "name": "com.cpdm.host",
  "description": "CPDM native messaging bridge",
  "path": "$HOST_PATH",
  "type": "stdio",
  "allowed_origins": ["chrome-extension://$EXTENSION_ID/"]
}
EOF
}

write_chrome_manifest "$HOME/.config/google-chrome/NativeMessagingHosts"
write_chrome_manifest "$HOME/.config/chromium/NativeMessagingHosts"
write_chrome_manifest "$HOME/.config/microsoft-edge/NativeMessagingHosts"

mkdir -p "$HOME/.mozilla/native-messaging-hosts"
cat > "$HOME/.mozilla/native-messaging-hosts/com.cpdm.host.json" <<EOF
{
  "name": "com.cpdm.host",
  "description": "CPDM native messaging bridge",
  "path": "$HOST_PATH",
  "type": "stdio",
  "allowed_extensions": ["cpdm@local"]
}
EOF

echo "Installed native messaging host for extension $EXTENSION_ID"
echo "Finish by setting the RPC endpoint and token in the extension options."
