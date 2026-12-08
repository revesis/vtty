const fs = require('fs');
const LOG = 'C:/Users/yuki/AppData/Local/Temp/dsr.txt';
fs.writeFileSync(LOG, 'start tty=' + process.stdin.isTTY + '\n');
process.stdout.write('\x1b[6n');
process.stdin.setRawMode(true);
process.stdin.resume();
let chunks = 0;
process.stdin.on('data', b => {
  chunks++;
  if (chunks < 40) fs.appendFileSync(LOG, 'chunk ' + b.length + ' ' + JSON.stringify(b.toString('latin1')) + '\n');
});
setTimeout(() => { fs.appendFileSync(LOG, 'total chunks=' + chunks + '\n'); process.exit(0); }, 4000);
