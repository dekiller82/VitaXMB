const http=require('http'),fs=require('fs'),path=require('path');const dir=process.argv[2];
http.createServer((q,r)=>{r.setHeader('Access-Control-Allow-Origin','*');r.setHeader('Access-Control-Allow-Methods','PUT');r.setHeader('Access-Control-Allow-Headers','*');r.setHeader('Access-Control-Allow-Private-Network','true');if(q.method!=='PUT'){r.end();return}
const n=path.basename(q.url);const b=[];q.on('data',d=>b.push(d));q.on('end',()=>{fs.writeFileSync(path.join(dir,n),Buffer.concat(b));r.end('ok')})}).listen(8766,'127.0.0.1');
