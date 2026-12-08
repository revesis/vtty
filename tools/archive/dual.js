const fs = require('fs');
const L = 'C:/Users/yuki/AppData/Local/Temp/dual.txt';
const file = process.env.VTTY_SIZE_FILE;
const out = process.stdout;
fs.writeFileSync(L, 'start cols=' + out.columns + ' file=' + (file || '-') + '\n');
process.stdin.setRawMode(true);
process.stdin.resume();
let n = 0;
setInterval(() => {
  let txt = '-';
  try { txt = fs.readFileSync(file, 'utf8').trim(); } catch (e) { txt = 'ERR'; }
  const ws = [0, 0];
  const rc = out._handle.getWindowSize(ws);
  fs.appendFileSync(L, 'poll file=[' + txt + '] getWindowSize rc=' + rc + ' ' + ws[0] + 'x' + ws[1] + ' columns=' + out.columns + '\n');
  if (++n > 12) process.exit(0);
}, 700).unref();
