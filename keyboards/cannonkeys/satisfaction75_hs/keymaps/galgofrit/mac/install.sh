#!/bin/sh
# Build encoder-sync and run it at login (LaunchAgent).
# Uninstall: launchctl bootout gui/$(id -u)/com.galgofrit.encoder-sync
#            rm ~/Library/LaunchAgents/com.galgofrit.encoder-sync.plist ~/.local/bin/encoder-sync
set -e
cd "$(dirname "$0")"

LABEL=com.galgofrit.encoder-sync
BIN="$HOME/.local/bin/encoder-sync"
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
LOG="$HOME/Library/Logs/encoder-sync.log"

mkdir -p "$(dirname "$BIN")" "$(dirname "$PLIST")"
swiftc -O -o "$BIN" encoder-sync.swift

cat > "$PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key><string>$LABEL</string>
    <key>ProgramArguments</key><array><string>$BIN</string></array>
    <key>RunAtLoad</key><true/>
    <key>KeepAlive</key><true/>
    <key>StandardOutPath</key><string>$LOG</string>
    <key>StandardErrorPath</key><string>$LOG</string>
</dict>
</plist>
EOF

launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || true
launchctl bootstrap "gui/$(id -u)" "$PLIST"
echo "Installed. Log: $LOG"
