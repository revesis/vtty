#!/bin/sh
stty raw -echo 2>/dev/null
NODE_WIN=$(cygpath -w /c/node-win7/node.exe)
CLI_WIN=$(cygpath -w /d/npm-global/node_modules/@anthropic-ai/claude-code/cli.js)
SET_WIN=$(cygpath -w "$HOME/.claude/huggingface.json")
cd /d/git2/codebuddy
exec /d/git2/codebuddy/vtty/bridge.exe "$NODE_WIN" "$CLI_WIN" --settings "$SET_WIN"
