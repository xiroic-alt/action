// Scan PNGs stay in the app sandbox. Nothing here starts a scanner or OCR session.
function readScan(fs: any, uri: string, remaining: number): ArrayBuffer {
  const path = uri.replace(/^file:\/\//, "");
  const size = Number(fs.statSync(path)?.size);
  if (!size || size < 33) throw new Error("图片已失效，请移除后重新扫描");
  if (size > remaining) throw new Error("文件过大，请分批拼图");
  const buf = fs.readFileSync(path, "buffer");
  if (!(buf instanceof ArrayBuffer) || buf.byteLength !== size) throw new Error("图片读取不完整");
  return buf;
}

export function saveScan(buf: ArrayBuffer, kind: 'scan' | 'joined'): string {
  const fs = (globalThis as any).require('fs');
  if (!(buf instanceof ArrayBuffer) || buf.byteLength < 33 || new DataView(buf).getUint32(0) !== 0x89504e47)
    throw new Error('没有有效的扫描图');
  fs.mkdirSync('data://scans', {recursive:true});
  const uri = `data://scans/${kind}_${Date.now()}_${Math.floor(Math.random()*1000000)}.png`;
  if (fs.existsSync(uri)) throw new Error('文件名冲突，请重试');
  try {
    if (!fs.writeFileSync(uri, new Uint8Array(buf)) || fs.statSync(uri)?.size !== buf.byteLength)
      throw new Error('保存失败，请检查剩余空间');
  } catch (err) {
    try { fs.unlinkSync(uri); } catch {}
    throw err;
  }
  return uri;
}

export function joinScans(paths: string[]) {
  if (paths.length < 2 || paths.length > 8) throw new Error('每次可拼 2–8 张扫描图');
  const req = (globalThis as any).require;
  const fs = req('fs');
  let left = 24 * 1024 * 1024;
  const inputs = paths.map((path, i) => {
    try {
      const buf = readScan(fs, path, left);
      left -= buf.byteLength;
      return buf;
    } catch (e:any) { throw new Error(`第 ${i+1} 张：${e.message || e}`); }
  });
  const buf = req('pencollage').joinPng(...inputs);
  const header = new DataView(buf);
  return { width: header.getUint32(16), height: header.getUint32(20), uri: saveScan(buf, 'joined') };
}
