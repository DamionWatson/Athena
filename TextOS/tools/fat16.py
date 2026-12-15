"""Minimal FAT16 implementation for building and inspecting TextOS disk images.

Supports 8.3 file names, subdirectories, reading and writing files. It is
used by mkimage.py to format the data partition and copy files in, by
fsutil.py to work with an image from the host, and by the tests to check
what the OS wrote.
"""
import struct
import time

SECTOR = 512
ATTR_READONLY, ATTR_HIDDEN, ATTR_SYSTEM, ATTR_VOLUME, ATTR_DIR, ATTR_ARCHIVE = 1, 2, 4, 8, 0x10, 0x20
ATTR_LFN = 0x0F
EOC = 0xFFFF
VALID_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'()-@^_`{}~")


class FsError(Exception):
    pass


def to_83(name: str) -> bytes:
    """Convert 'readme.txt' to b'README  TXT'. Raises FsError if not a valid 8.3 name."""
    if name in (".", ".."):
        return name.encode().ljust(11)
    upper = name.upper()
    base, dot, ext = upper.partition(".")
    if not base or len(base) > 8 or len(ext) > 3 or "." in ext:
        raise FsError(f"not a valid 8.3 file name: {name!r}")
    if any(c not in VALID_CHARS for c in base + ext):
        raise FsError(f"invalid character in file name: {name!r}")
    return (base.ljust(8) + ext.ljust(3)).encode("ascii")


def from_83(raw: bytes) -> str:
    base = raw[:8].decode("latin-1").rstrip()
    ext = raw[8:11].decode("latin-1").rstrip()
    return f"{base}.{ext}" if ext else base


def fat_datetime(t=None):
    lt = time.localtime(t)
    date = ((max(lt.tm_year, 1980) - 1980) << 9) | (lt.tm_mon << 5) | lt.tm_mday
    tm = (lt.tm_hour << 11) | (lt.tm_min << 5) | (lt.tm_sec // 2)
    return date, tm


def split_path(path: str):
    return [p for p in path.replace("\\", "/").split("/") if p]


class Entry:
    """A directory entry plus where it lives (so it can be rewritten)."""

    def __init__(self, raw: bytes, offset: int):
        self.raw = bytearray(raw)
        self.offset = offset            # absolute byte offset in the image

    name = property(lambda self: from_83(bytes(self.raw[:11])))
    attr = property(lambda self: self.raw[11])
    is_dir = property(lambda self: bool(self.raw[11] & ATTR_DIR))
    cluster = property(lambda self: struct.unpack_from("<H", self.raw, 26)[0])
    size = property(lambda self: struct.unpack_from("<I", self.raw, 28)[0])


class Fat16:
    def __init__(self, image: bytearray, part_lba: int):
        self.img = image
        self.base = part_lba * SECTOR
        self._load_bpb()

    # ---------- formatting ----------
    @classmethod
    def format(cls, image: bytearray, part_lba: int, part_sectors: int, label="TEXTOS", spc=4):
        reserved, nfats, root_entries = 1, 2, 512
        root_sectors = root_entries * 32 // SECTOR
        fat_sectors = 1
        while True:                      # settle FAT size vs. cluster count
            data = part_sectors - reserved - nfats * fat_sectors - root_sectors
            clusters = data // spc
            need = ((clusters + 2) * 2 + SECTOR - 1) // SECTOR
            if need <= fat_sectors:
                break
            fat_sectors = need
        if not 4085 <= clusters < 65525:
            raise FsError(f"{clusters} clusters is outside the FAT16 range; change the size or cluster size")

        bs = bytearray(SECTOR)
        bs[0:3] = b"\xEB\x3C\x90"
        bs[3:11] = b"TEXTOS  "
        struct.pack_into("<HBHBHHBHHHII", bs, 11,
                         SECTOR, spc, reserved, nfats, root_entries,
                         part_sectors if part_sectors < 0x10000 else 0, 0xF8, fat_sectors,
                         63, 16, part_lba, part_sectors if part_sectors >= 0x10000 else 0)
        struct.pack_into("<BBBI", bs, 36, 0x80, 0, 0x29, int(time.time()) & 0xFFFFFFFF)
        bs[43:54] = label.upper().encode("ascii")[:11].ljust(11)
        bs[54:62] = b"FAT16   "
        # Boot code: print nothing, just halt (this partition is data only).
        bs[62:66] = b"\xFA\xF4\xEB\xFD"            # cli; hlt; jmp $-1
        bs[510:512] = b"\x55\xAA"

        base = part_lba * SECTOR
        image[base:base + part_sectors * SECTOR] = bytes(part_sectors * SECTOR)
        image[base:base + SECTOR] = bs
        for i in range(nfats):
            off = base + (reserved + i * fat_sectors) * SECTOR
            struct.pack_into("<HH", image, off, 0xFFF8, 0xFFFF)
        fs = cls(image, part_lba)
        # volume label entry in the root directory
        vol = bytearray(32)
        vol[0:11] = label.upper().encode("ascii")[:11].ljust(11)
        vol[11] = ATTR_VOLUME
        d, t = fat_datetime()
        struct.pack_into("<HH", vol, 22, t, d)
        image[fs.root_off:fs.root_off + 32] = vol
        return fs

    # ---------- low level ----------
    def _load_bpb(self):
        b = self.img
        o = self.base
        if b[o + 510:o + 512] != b"\x55\xAA":
            raise FsError("partition has no boot signature")
        (self.bps, self.spc, self.reserved, self.nfats, self.root_entries, tot16, _media,
         self.fat_sectors, _spt, _heads, _hidden, tot32) = struct.unpack_from("<HBHBHHBHHHII", b, o + 11)
        if self.bps != SECTOR:
            raise FsError("only 512-byte sectors are supported")
        self.total = tot16 or tot32
        self.fat_off = o + self.reserved * SECTOR
        self.root_off = self.fat_off + self.nfats * self.fat_sectors * SECTOR
        self.data_off = self.root_off + self.root_entries * 32
        self.cluster_bytes = self.spc * SECTOR
        data_sectors = self.total - (self.data_off - o) // SECTOR
        self.clusters = data_sectors // self.spc

    def fat_get(self, c):
        return struct.unpack_from("<H", self.img, self.fat_off + c * 2)[0]

    def fat_set(self, c, v):
        for i in range(self.nfats):
            struct.pack_into("<H", self.img, self.fat_off + i * self.fat_sectors * SECTOR + c * 2, v)

    def cluster_off(self, c):
        return self.data_off + (c - 2) * self.cluster_bytes

    def chain(self, c):
        out = []
        while 2 <= c < 0xFFF8:
            out.append(c)
            c = self.fat_get(c)
        return out

    def alloc(self, count):
        free = [c for c in range(2, self.clusters + 2) if self.fat_get(c) == 0][:count]
        if len(free) < count:
            raise FsError("disk full")
        for a, b in zip(free, free[1:] + [None]):
            self.fat_set(a, b if b else EOC)
        for c in free:
            o = self.cluster_off(c)
            self.img[o:o + self.cluster_bytes] = bytes(self.cluster_bytes)
        return free

    def free_chain(self, c):
        for x in self.chain(c):
            self.fat_set(x, 0)

    def free_clusters(self):
        return sum(1 for c in range(2, self.clusters + 2) if self.fat_get(c) == 0)

    # ---------- directories ----------
    def _dir_slots(self, cluster):
        """Yield absolute offsets of every 32-byte slot in a directory."""
        if cluster == 0:
            for i in range(self.root_entries):
                yield self.root_off + i * 32
        else:
            for c in self.chain(cluster):
                o = self.cluster_off(c)
                for i in range(self.cluster_bytes // 32):
                    yield o + i * 32

    def entries(self, cluster):
        for off in self._dir_slots(cluster):
            raw = bytes(self.img[off:off + 32])
            if raw[0] == 0:
                return
            if raw[0] == 0xE5 or raw[11] == ATTR_LFN or raw[11] & ATTR_VOLUME:
                continue
            yield Entry(raw, off)

    def _find(self, cluster, name):
        want = to_83(name)
        for e in self.entries(cluster):
            if bytes(e.raw[:11]) == want:
                return e
        return None

    def _free_slot(self, cluster):
        for off in self._dir_slots(cluster):
            if self.img[off] in (0, 0xE5):
                return off
        if cluster == 0:
            raise FsError("root directory is full")
        last = self.chain(cluster)[-1]
        new = self.alloc(1)[0]
        self.fat_set(last, new)
        return self.cluster_off(new)

    def lookup(self, path):
        """Return (Entry or None for root, cluster of the item)."""
        cluster, entry = 0, None
        for part in split_path(path):
            if entry is not None and not entry.is_dir:
                raise FsError(f"not a directory: {path}")
            entry = self._find(cluster, part)
            if entry is None:
                raise FsError(f"not found: {path}")
            cluster = entry.cluster
        return entry, cluster

    def _parent(self, path):
        parts = split_path(path)
        if not parts:
            raise FsError("path names the root directory")
        entry, cluster = self.lookup("/".join(parts[:-1]))
        if entry is not None and not entry.is_dir:
            raise FsError(f"not a directory: {path}")
        return cluster, parts[-1]

    def _new_entry(self, parent, name, attr, cluster, size):
        raw = bytearray(32)
        raw[0:11] = to_83(name)
        raw[11] = attr
        d, t = fat_datetime()
        struct.pack_into("<HHH", raw, 14, t, d, d)    # create time/date, access date
        struct.pack_into("<HHHI", raw, 22, t, d, cluster, size)
        off = self._free_slot(parent)
        self.img[off:off + 32] = raw
        return Entry(raw, off)

    # ---------- public API ----------
    def listdir(self, path="/"):
        entry, cluster = self.lookup(path)
        if entry is not None and not entry.is_dir:
            raise FsError(f"not a directory: {path}")
        return [e for e in self.entries(cluster) if e.name not in (".", "..")]

    def mkdir(self, path, exist_ok=False):
        parent, name = self._parent(path)
        if self._find(parent, name):
            if exist_ok:
                return
            raise FsError(f"already exists: {path}")
        c = self.alloc(1)[0]
        self._new_entry(parent, name, ATTR_DIR, c, 0)
        o = self.cluster_off(c)
        d, t = fat_datetime()
        for i, (n, cl) in enumerate(((".", c), ("..", parent))):
            raw = bytearray(32)
            raw[0:11] = to_83(n)
            raw[11] = ATTR_DIR
            struct.pack_into("<HHH", raw, 14, t, d, d)
            struct.pack_into("<HHH", raw, 22, t, d, cl)
            self.img[o + i * 32:o + i * 32 + 32] = raw

    def makedirs(self, path):
        parts = split_path(path)
        for i in range(1, len(parts) + 1):
            self.mkdir("/".join(parts[:i]), exist_ok=True)

    def write_file(self, path, data: bytes):
        parent, name = self._parent(path)
        old = self._find(parent, name)
        if old is not None:
            if old.is_dir:
                raise FsError(f"is a directory: {path}")
            self.remove(path)
        count = (len(data) + self.cluster_bytes - 1) // self.cluster_bytes
        clusters = self.alloc(count) if count else []
        for i, c in enumerate(clusters):
            chunk = data[i * self.cluster_bytes:(i + 1) * self.cluster_bytes]
            o = self.cluster_off(c)
            self.img[o:o + len(chunk)] = chunk
        self._new_entry(parent, name, ATTR_ARCHIVE, clusters[0] if clusters else 0, len(data))

    def read_file(self, path) -> bytes:
        entry, _ = self.lookup(path)
        if entry is None or entry.is_dir:
            raise FsError(f"is a directory: {path}")
        out = bytearray()
        for c in self.chain(entry.cluster):
            o = self.cluster_off(c)
            out += self.img[o:o + self.cluster_bytes]
        return bytes(out[:entry.size])

    def remove(self, path):
        entry, cluster = self.lookup(path)
        if entry is None:
            raise FsError("cannot remove the root directory")
        if entry.is_dir and self.listdir(path):
            raise FsError(f"directory not empty: {path}")
        if cluster:
            self.free_chain(cluster)
        self.img[entry.offset] = 0xE5
