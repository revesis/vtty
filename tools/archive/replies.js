const fs = require('fs');
const LOG = 'C:/Users/yuki/AppData/Local/Temp/replies.txt';
fs.writeFileSync(LOG, 'start\n');
process.stdin.setRawMode(true); process.stdin.resume();
let n = 0;
process.stdin.on('data', b => { n++; fs.appendFileSync(LOG, 'chunk ' + b.length + ' ' + JSON.stringify(b.toString('hex')) + '\n'); });
process.stdout.write('\x1b[6n\x1b[c\x1b[>q');
setTimeout(() => { fs.appendFileSync(LOG, 'total=' + n + '\n'); process.exit(0); }, 3000);
