const fs = require('fs');
const LOG = 'C:/Users/yuki/AppData/Local/Temp/loop.txt';
fs.writeFileSync(LOG, 'start\n');
process.stdin.setRawMode(true);
process.stdin.resume();
let n = 0, bytes = 0;
process.stdout.write('PING-ABC\n');
process.stdin.on('data', b => { n++; bytes += b.length; });
setTimeout(() => {
  fs.appendFileSync(LOG, 'chunks=' + n + ' bytes=' + bytes + '\n');
  process.exit(0);
}, 2500);
