const fs = require('fs');
const L = 'C:/Users/yuki/AppData/Local/Temp/gw.txt';
const out = process.stdout;
fs.writeFileSync(L, 'start nodeCols=' + out.columns + '\n');
process.stdin.setRawMode(true);
process.stdin.resume();
let n = 0;
const t = setInterval(() => {
  const ws = [0, 0];
  const rc = out._handle.getWindowSize(ws);
  fs.appendFileSync(L, 'poll rc=' + rc + ' ' + ws[0] + 'x' + ws[1] + ' cached=' + out.columns + '\n');
  if (++n > 16) { clearInterval(t); process.exit(0); }
}, 600);
