const s = process.stdout, i = process.stdin;
process.stdout.write('isTTY=' + s.isTTY + ' cols=' + s.columns + ' rows=' + s.rows +
  ' stdinTTY=' + i.isTTY + '\r\n');
setTimeout(()=>process.exit(0), 300);
