const fs = require('fs');
const LOG = 'C:/Users/yuki/AppData/Local/Temp/pastebytes.txt';
fs.writeFileSync(LOG, 'start\n');
process.stdin.setRawMode(true);
process.stdin.resume();
process.stdin.on('data', b => {
  fs.appendFileSync(LOG, 'chunk ' + b.length + ' ' + JSON.stringify(b.toString("hex")) + '\n');
});
setTimeout(() => { process.exit(0); }, 8000);
