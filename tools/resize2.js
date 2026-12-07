const fs = require('fs');
const L = 'C:/Users/yuki/AppData/Local/Temp/rz10.txt';
fs.writeFileSync(L, 'start cols=' + process.stdout.columns + ' rows=' + process.stdout.rows + '\n');
process.stdin.setRawMode(true);
process.stdin.resume();
process.on('SIGWINCH', () => {
  fs.appendFileSync(L, 'SIGWINCH cols=' + (process.stdout.columns || '?') + '\n');
  process.stdout._refreshSize?.();
});
process.stdout.on('resize', () => {
  fs.appendFileSync(L, 'resize event -> ' + process.stdout.columns + 'x' + process.stdout.rows + '\n');
});
setTimeout(() => {
  fs.appendFileSync(L, 'end cols=' + process.stdout.columns + ' rows=' + process.stdout.rows + '\n');
  process.exit(0);
}, 14000);
