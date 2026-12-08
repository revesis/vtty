const fs = require('fs');
const L = 'C:/Users/yuki/AppData/Local/Temp/rz6.txt';
fs.writeFileSync(L, 'start cols=' + process.stdout.columns + ' rows=' + process.stdout.rows + '\n');
process.stdin.setRawMode(true);
process.stdin.resume();
process.stdout.on('resize', () => {
  fs.appendFileSync(L, 'resize event -> ' + process.stdout.columns + 'x' + process.stdout.rows + '\n');
});
setTimeout(() => {
  fs.appendFileSync(L, 'end cols=' + process.stdout.columns + ' rows=' + process.stdout.rows + '\n');
  process.exit(0);
}, 12000);
