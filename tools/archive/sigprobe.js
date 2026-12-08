const fs = require('fs');
const L = 'C:/Users/yuki/AppData/Local/Temp/sigwinch.txt';
fs.writeFileSync(L, 'start cols=' + process.stdout.columns + '\n');
process.stdin.setRawMode(true);
process.stdin.resume();
process.on('SIGWINCH', () => {
  fs.appendFileSync(L, 'SIGWINCH -> cols now ' + process.stdout.columns + '\n');
});
process.stdout.on('resize', () => {
  fs.appendFileSync(L, 'resize event -> ' + process.stdout.columns + 'x' + process.stdout.rows + '\n');
});
setTimeout(() => { fs.appendFileSync(L, 'end cols=' + process.stdout.columns + '\n'); process.exit(0); }, 14000);
