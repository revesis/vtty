let got = '';
process.stdin.setEncoding('utf8');
process.stdin.on('data', d => { got += d; });
process.stdin.on('end', () => { process.stdout.write('GOT[' + got + ']\n'); });
setTimeout(() => { process.stdout.write('GOT[' + got + ']\n'); process.exit(0); }, 1500);
