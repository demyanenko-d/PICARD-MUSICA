#!/bin/sh
# remote.sh КОМАНДА...: строки команд авторежима в порт платы через захват
# журнала (capture_stream.ps1 читает tmp/claude/remote_cmd.txt).
# Пример: sh scripts/remote/remote.sh ping "key ENTER 100"
cd "$(dirname "$0")/../.." || exit 1
mkdir -p tmp/claude
: > tmp/claude/remote_cmd.tmp
for c in "$@"; do printf '%s\n' "$c" >> tmp/claude/remote_cmd.tmp; done
while [ -f tmp/claude/remote_cmd.txt ]; do sleep 0.2; done
mv tmp/claude/remote_cmd.tmp tmp/claude/remote_cmd.txt
