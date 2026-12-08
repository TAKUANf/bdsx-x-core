import { createHash, randomBytes } from "crypto";
import * as fs from "fs";
import * as path from "path";
import { hashString } from "../util";

export async function identifyExecutable(filename: string): Promise<{ sizeOfImage: number; md5: Buffer; sha256: string }> {
    const fd = fs.openSync(filename, "r");
    try {
        const dos = Buffer.alloc(64);
        if (fs.readSync(fd, dos, 0, dos.length, 0) !== dos.length || dos.readUInt16LE(0) !== 0x5a4d) throw Error("Expected a PE executable");
        const pe = Buffer.alloc(84);
        if (
            fs.readSync(fd, pe, 0, pe.length, dos.readUInt32LE(60)) !== pe.length ||
            pe.readUInt32LE(0) !== 0x4550 ||
            pe.readUInt16LE(4) !== 0x8664 ||
            pe.readUInt16LE(20) < 60 ||
            pe.readUInt16LE(24) !== 0x20b
        ) {
            throw Error("Expected a Windows x64 PE32+ executable");
        }
        const md5 = createHash("md5");
        const sha256 = createHash("sha256");
        for await (const chunk of fs.createReadStream(filename, { fd, autoClose: false, start: 0 })) {
            md5.update(chunk);
            sha256.update(chunk);
        }
        return { sizeOfImage: pe.readUInt32LE(80), md5: md5.digest(), sha256: sha256.digest("hex") };
    } finally {
        fs.closeSync(fd);
    }
}

/** The native loader jumps to the header's main RVA. Some PDB-free native runs leave that field uninitialized. */
export function validateCacheMain(filename: string, expectedMd5: string, sizeOfImage?: number): void {
    const fd = fs.openSync(filename, "r");
    try {
        const header = Buffer.alloc(28);
        if (fs.readSync(fd, header, 0, header.length, 0) !== header.length) throw Error("Truncated L1 header: " + filename);
        if (header.readUInt32LE(0) !== 1) throw Error("Unsupported L1 version: " + filename);
        if (header.toString("hex", 4, 20) !== expectedMd5.toLowerCase()) throw Error("L1 executable MD5 mismatch: " + filename);
        const main = header.readUInt32LE(20);
        const capacity = header.readUInt32LE(24);
        const size = fs.fstatSync(fd).size;
        const namesBegin = header.length + capacity * 12;
        if (capacity === 0 || namesBegin >= size) throw Error("Invalid L1 hash table size: " + filename);
        const key = Buffer.from("main\0");
        const hash = hashString("main");
        const row = Buffer.alloc(12);
        const name = Buffer.alloc(key.length);
        for (let i = 0; i < capacity; i++) {
            const slot = (hash + i) % capacity;
            if (fs.readSync(fd, row, 0, row.length, header.length + slot * row.length) !== row.length) throw Error("Truncated L1 hash table: " + filename);
            const offset = row.readUInt32LE(4);
            if (offset === 0) break;
            if (row.readUInt32LE(0) !== hash) continue;
            if (offset < namesBegin || offset + key.length > size) continue;
            if (fs.readSync(fd, name, 0, key.length, offset) === key.length && name.equals(key)) {
                if (main === 0 || row.readUInt32LE(8) !== main) throw Error("Header and indexed main RVA disagree: " + filename);
                if (sizeOfImage !== undefined && main >= sizeOfImage) throw Error("Indexed main RVA is outside the executable image: " + filename);
                return;
            }
        }
        throw Error("No indexed main in L1: " + filename);
    } finally {
        fs.closeSync(fd);
    }
}

/** Build the native v1 hash table from names and RVAs verified for this executable. */
export async function packSymbols(manifestPath: string, executablePath: string, outputPath: string): Promise<number> {
    const canonical = (name: string): string => (fs.existsSync(name) ? fs.realpathSync(name) : path.resolve(name));
    const outputs = [outputPath];
    const basename = path.basename(outputPath);
    const installed = (process.platform === "win32" ? basename.toLowerCase() : basename) === "pdbcache.bin";
    const derivedCache = path.join(path.dirname(outputPath), "pdbcache.l2");
    if (installed) outputs.push(derivedCache);
    if ([manifestPath, executablePath].some(input => outputs.some(output => path.relative(canonical(input), canonical(output)) === ""))) {
        throw Error("Cache output paths must differ from both inputs");
    }
    const manifest = JSON.parse(fs.readFileSync(manifestPath, "utf8").replace(/^\uFEFF/, ""));
    if (!manifest || typeof manifest.executableSha256 !== "string" || !/^[0-9a-f]{64}$/i.test(manifest.executableSha256) || !Array.isArray(manifest.symbols)) {
        throw Error("Expected executableSha256 and an array of {name, rva} entries in the manifest");
    }
    const exe = await identifyExecutable(executablePath);
    if (exe.sha256 !== manifest.executableSha256.toLowerCase()) throw Error("Executable SHA-256 does not match the symbol manifest");

    const symbols = new Map<string, number>();
    for (const entry of manifest.symbols) {
        if (!entry || typeof entry.name !== "string" || !entry.name.length || entry.name.includes("\0") || Buffer.from(entry.name).toString() !== entry.name) {
            throw Error("Invalid symbol name in manifest");
        }
        if (!Number.isInteger(entry.rva) || entry.rva <= 0 || entry.rva >= exe.sizeOfImage) throw Error("RVA is outside the image for " + entry.name);
        if (symbols.has(entry.name)) throw Error("Duplicate symbol in manifest: " + entry.name);
        symbols.set(entry.name, entry.rva);
    }
    const main = symbols.get("main");
    if (main === undefined) throw Error("A verified main entry is required by the native cache loader");

    const names = Array.from(symbols.keys()).sort();
    const capacity = names.length * 2;
    let nameOffset = 28 + capacity * 12;
    const size = names.reduce((bytes, name) => bytes + Buffer.byteLength(name) + 1, nameOffset);
    if (size > 0xffffffff) throw Error("Symbol table exceeds the v1 format limit");
    const cache = Buffer.alloc(size);
    cache.writeUInt32LE(1, 0);
    exe.md5.copy(cache, 4);
    cache.writeUInt32LE(main, 20);
    cache.writeUInt32LE(capacity, 24);
    for (const name of names) {
        const hash = hashString(name);
        let slot = hash % capacity;
        while (cache.readUInt32LE(28 + slot * 12 + 4) !== 0) slot = (slot + 1) % capacity;
        const offset = 28 + slot * 12;
        cache.writeUInt32LE(hash, offset);
        cache.writeUInt32LE(nameOffset, offset + 4);
        cache.writeUInt32LE(symbols.get(name)!, offset + 8);
        nameOffset += cache.write(name, nameOffset) + 1;
    }

    if (installed && fs.existsSync(outputPath) && fs.statSync(outputPath).size === cache.length && fs.readFileSync(outputPath).equals(cache)) {
        return names.length;
    }
    const temporary = outputPath + "." + randomBytes(8).toString("hex") + ".tmp";
    const fd = fs.openSync(temporary, "wx");
    try {
        try {
            fs.writeFileSync(fd, cache);
        } finally {
            fs.closeSync(fd);
        }
        // L2 memoizes L1 addresses and virtual slots under the executable MD5, which does not change on a same-build correction.
        if (installed) {
            try {
                fs.unlinkSync(derivedCache);
            } catch (err) {
                if (err.code !== "ENOENT") throw err;
            }
        }
        fs.renameSync(temporary, outputPath);
    } catch (err) {
        fs.unlinkSync(temporary);
        throw err;
    }
    return names.length;
}

if (require.main === module) {
    const [manifest, executable, output] = process.argv.slice(2);
    if (!output || process.argv.length !== 5) {
        console.error("Usage: npm run packsymbols -- <manifest.json> <bedrock_server.exe> <output.bin>");
        process.exitCode = 1;
    } else {
        packSymbols(manifest, executable, output).then(
            count => console.log(`Packed ${count} symbol names into ${output}`),
            err => {
                console.error(err.message);
                process.exitCode = 1;
            },
        );
    }
}
