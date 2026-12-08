import * as fs from "fs";
import * as path from "path";
import { cgate, NativePointer } from "../ts/bdsx/core";
import { hashString } from "../ts/bdsx/util";

export class PdbCacheReader {
    private readonly base = cgate.GetModuleHandleW(null);
    private readonly buf: Buffer;
    private readonly capacity: number;
    private readonly namesBegin: number;
    public readonly mainRva: number;
    public readonly md5Hex: string;

    constructor(cachePath?: string) {
        const resolved = cachePath ?? path.join(path.dirname(process.execPath), "pdbcache.bin");
        this.buf = fs.readFileSync(resolved);
        if (this.buf.length < 28) throw Error(`Truncated pdbcache.bin: ${resolved}`);
        const version = this.buf.readUInt32LE(0);
        if (version !== 1) throw Error(`Unsupported pdbcache.bin version: ${version}`);
        this.md5Hex = this.buf.toString("hex", 4, 20);
        this.mainRva = this.buf.readUInt32LE(20);
        this.capacity = this.buf.readUInt32LE(24);
        this.namesBegin = 28 + this.capacity * 12;
    }

    getRva(symbolName: string): number {
        const hash = hashString(symbolName) >>> 0;
        const key = Buffer.from(symbolName + "\0", "utf8");
        for (let i = 0; i < this.capacity; i++) {
            const slot = (hash + i) % this.capacity;
            const rowOff = 28 + slot * 12;
            const nameOff = this.buf.readUInt32LE(rowOff + 4);
            if (nameOff === 0) break;
            if (this.buf.readUInt32LE(rowOff) !== hash) continue;
            if (nameOff < this.namesBegin || nameOff + key.length > this.buf.length) continue;
            if (this.buf.subarray(nameOff, nameOff + key.length).equals(key)) {
                return this.buf.readUInt32LE(rowOff + 8);
            }
        }
        throw Error(`Symbol not found in pdbcache.bin: ${symbolName}`);
    }

    getPtr(symbolName: string): NativePointer {
        return this.base.add(this.getRva(symbolName));
    }
}
