#!/usr/bin/env python3
"""The same install as link_install.c, but into OWON's real bootloader code, in an emulator. Needs your own read-out of it.

    pip install unicorn          and a C compiler, cc
    python3 bootloader_run.py BOOTLOADER.bin IMAGE.bin MUPD_DIR R6

BOOTLOADER.bin: the 10,240 bytes at 0x08000000. MUPD_DIR: a folder with mupd.c, mupd.h and sha256.c."""
import ctypes as C, os, struct, subprocess, sys, tempfile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn import arm_const as A

boot, image, mupd = open(sys.argv[1], 'rb').read()[:10240], open(sys.argv[2], 'rb').read(), sys.argv[3]
r6 = int(sys.argv[4], 0)
FLASH, APP, PACK, RCU, USART, FMC, STUB = 0x08000000, 0x08002800, 10240, 0x40021000, 0x40013800, 0x40022000, 0x0FFF0000
MS = 74664                                      # instructions in 1 ms, from the length of the bootloader's delay loop
BYTE = int(MS * 0.0868)                         # 115200 baud
packs = -(-len(image) // PACK)

uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
for base, size in ((FLASH, 0x40000), (0x20000000, 0x10000), (0x40000000, 0x100000), (0xE0000000, 0x100000),
                   (0x42000000, 0x2000000), (STUB, 0x1000)):
    uc.mem_map(base, size)
uc.mem_write(FLASH, boot + b'\xff' * (0x40000 - len(boot)))
uc.mem_write(STUB, b'\xe0\x47\xfe\xe7')         # blx r12; b .
now, byte, sent, page = 0, None, bytearray(), 0


def read(_, access, addr, size, value, __):
    global byte
    a = addr & ~3
    v = struct.unpack('<I', uc.mem_read(a, 4))[0]
    if a == RCU: v |= 1 << 1 | 1 << 17 | 1 << 25 | 1 << 27 | 1 << 29
    elif a == RCU + 4: v = v & ~0xC | (v & 3) << 2
    elif a == USART: v = 0xC0 | (0x20 if byte is not None else 0)
    elif a == USART + 4: v, byte = byte or 0, None
    elif a == FMC + 0xC: v = 0x20               # flash: done
    else: return
    uc.mem_write(a, struct.pack('<I', v))


def write(_, access, addr, size, value, __):
    global page
    if addr == USART + 4: sent.append(value & 0xFF)
    elif addr == FMC + 0x14: page = value & ~0x7FF
    elif addr == FMC + 0x10 and value & 0x42 == 0x42: uc.mem_write(page, b'\xff' * 0x800)      # page erase


uc.hook_add(UC_HOOK_MEM_READ, read, begin=0x40000000, end=0x400FFFFF)
uc.hook_add(UC_HOOK_MEM_WRITE, write, begin=0x40000000, end=0x400FFFFF)
SAVED = [getattr(A, f'UC_ARM_REG_R{i}') for i in range(13)] + [A.UC_ARM_REG_SP, A.UC_ARM_REG_LR, A.UC_ARM_REG_XPSR]
sp, pc = struct.unpack_from('<II', boot)
handler = struct.unpack_from('<I', boot, 4 * (16 + 37))[0]
uc.reg_write(A.UC_ARM_REG_SP, sp)
uc.reg_write(A.UC_ARM_REG_R6, r6)


def run(n):
    """n instructions. True once the bootloader has started the firmware"""
    global now, pc
    while n > 0:
        k = min(n, 20000)
        uc.emu_start(pc | 1, 0, count=k)
        pc = uc.reg_read(A.UC_ARM_REG_PC)
        now, n = now + k, n - k
        if APP <= pc < FLASH + 0x40000: return True


def deliver(b):
    global byte
    byte = b
    if not uc.mem_read(USART + 0xC, 1)[0] & 0x20: return
    keep = [uc.reg_read(r) for r in SAVED]
    uc.reg_write(A.UC_ARM_REG_SP, keep[13] - 64 & ~7)
    uc.reg_write(A.UC_ARM_REG_R12, handler | 1)
    uc.emu_start(STUB | 1, STUB + 2, count=5000)
    for r, v in zip(SAVED, keep): uc.reg_write(r, v)


# the Link's updater, built for this computer
so = os.path.join(tempfile.mkdtemp(), 'mupd.so')
subprocess.run(['cc', '-shared', '-fPIC', '-o', so, f'{mupd}/mupd.c', f'{mupd}/sha256.c'], check=True)
lib = C.CDLL(so)
lib.mupd_error.restype = C.c_char_p
WRITE, NOW = C.CFUNCTYPE(None, C.c_void_p, C.POINTER(C.c_uint8), C.c_size_t), C.CFUNCTYPE(C.c_uint32, C.c_void_p)
class IO(C.Structure): _fields_ = [('ctx', C.c_void_p), ('write', WRITE), ('now', NOW), ('reset', C.c_void_p), ('log', C.c_void_p)]
wire = bytearray()
io = IO(None, WRITE(lambda c, b, n: wire.extend(b[:n])), NOW(lambda c: now // MS), None, None)
u, img = C.create_string_buffer(4096), C.create_string_buffer(image, len(image))
if lib.mupd_start(u, C.byref(io), img, C.c_size_t(len(image)), False, 2): sys.exit('refused: ' + lib.mupd_error(u).decode())
DONE, FAILED, pack_bytes, seen, done_at, started = 9, 10, 0, 0, None, False
while not started and (done_at is None or now < done_at + 5000 * MS):
    end = now + 6 * MS                          # the Link looks at its serial port about every 6 ms
    while now < end and not started:
        if not wire:
            started = run(BYTE)
            continue
        deliver(wire.pop(0))
        # packs before the image's last end by their length, not by time: sent faster, to save yours
        fast = pack_bytes and pack_bytes < (packs - 1) * PACK
        pack_bytes += pack_bytes > 0
        started = run(400 if fast else BYTE)
    if len(sent) > seen:
        lib.mupd_rx(u, bytes(sent[seen:]), C.c_size_t(len(sent) - seen))
        seen = len(sent)
    before = len(wire)
    lib.mupd_tick(u)
    if not pack_bytes and len(wire) - before >= PACK: pack_bytes = 1
    if lib.mupd_state(u) == FAILED: sys.exit('the Link says: ' + lib.mupd_error(u).decode())
    if lib.mupd_state(u) == DONE and done_at is None: done_at = now
got = bytes(uc.mem_read(APP, len(image)))
print(f'r6 = {r6}: the Link says Done, {sum(x != y for x, y in zip(got, image))} of {len(image)} bytes wrong, '
      f'the bootloader {"starts the firmware" if started else "does not start the firmware"}')
