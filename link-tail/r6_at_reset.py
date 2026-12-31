#!/usr/bin/env python3
"""What is in r6 when a released OpenOWON image resets the chip on DIAG:RESET?

    pip install unicorn
    python3 r6_at_reset.py OpenOWON-0.2.6-rc2-xdm1241.bin ...

Starts the image in a Cortex-M4 emulator (no meter), waits for "app running" on its serial port, sends DIAG:RESET at
115200 baud and prints r6 at the write that resets the chip, 20 times, each time a little later than the one before. One
more try shows which instruction set r6. Only what the firmware needs to get there is modelled: clocks, SysTick and
USART0, with bytes received by interrupt (up to 0.2.6-rc1) or by DMA."""
import struct, sys
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn import arm_const as A

APP, USART, RCU, DMA_CH4, STUB = 0x08002800, 0x40013800, 0x40021000, 0x40020058, 0x0FFF0000
R6 = A.UC_ARM_REG_R6
SAVED = [getattr(A, f'UC_ARM_REG_R{i}') for i in range(13)] + [A.UC_ARM_REG_SP, A.UC_ARM_REG_LR, A.UC_ARM_REG_XPSR, A.UC_ARM_REG_FPSCR] \
    + [getattr(A, f'UC_ARM_REG_D{i}') for i in range(16)]


def r6_at_reset(image, tries=20):
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    for base, size in ((0x08000000, 0x40000), (0x20000000, 0x10000), (0x40000000, 0x100000), (0x60000000, 0x100000),
                       (0xE0000000, 0x100000), (STUB, 0x1000)):
        uc.mem_map(base, size)
    uc.mem_write(0x08000000, b'\xff' * 0x40000)
    uc.mem_write(APP, image)
    uc.mem_write(STUB, b'\xe0\x47\xfe\xe7')                       # blx r12; b .   (interrupt handlers are called from here)
    word = lambda a: struct.unpack('<I', uc.mem_read(a, 4))[0]
    put = lambda a, v: uc.mem_write(a, struct.pack('<I', v & 0xFFFFFFFF))
    sent, rx, found, last = bytearray(), bytearray(), [], {'r6': None, 'set at': None, 'before': None}

    def read(_, access, addr, size, value, __):
        a = addr & ~3
        v = word(a)
        if a == RCU: v |= 1 << 1 | 1 << 17 | 1 << 25 | 1 << 27 | 1 << 29          # clocks ready
        elif a == RCU + 4: v = v & ~0xC | (v & 3) << 2
        elif a == USART: v = v & ~0x20 | 0xC0 | (0x20 if rx else 0)
        elif a == USART + 4 and rx: v = rx.pop(0)
        elif a & 0xFFFFF3FF == 0x40012000 or a in (0x40012400, 0x40012800): v |= 2   # an ADC is done
        elif a in (0x40012408, 0x40012808): v &= ~0xC
        elif a == 0x40002804: v |= 0x20                                            # RTC registers free
        else: return
        put(a, v)

    def write(_, access, addr, size, value, __):
        if addr == USART + 4: sent.append(value & 0xFF)
        elif addr == 0xE000ED0C and value & 0xFFFF0004 == 0x05FA0004:
            found.append(uc.reg_read(R6))
            uc.emu_stop()

    def step(_, addr, size, __):                                 # once the command is there: which instruction changes r6
        v = uc.reg_read(R6)
        if v != last['r6']: last['set at'], last['r6'] = last['before'], v
        last['before'] = addr

    def tick(_, access, addr, size, value, __):                  # delays that poll SysTick's COUNTFLAG end
        polls[0] += 1
        put(0xE000E010, word(0xE000E010) & ~0x10000 | (polls[0] % 50 == 0) << 16)

    polls = [0]
    uc.hook_add(UC_HOOK_MEM_READ, read, begin=0x40000000, end=0x400FFFFF)
    uc.hook_add(UC_HOOK_MEM_READ, tick, begin=0xE000E010, end=0xE000E013)
    uc.hook_add(UC_HOOK_MEM_WRITE, write, begin=0x40000000, end=0xE00FFFFF)

    def interrupt(vector):
        keep = [uc.reg_read(r) for r in SAVED]
        uc.reg_write(A.UC_ARM_REG_SP, keep[13] - 128 & ~7)
        uc.reg_write(A.UC_ARM_REG_R12, word(word(0xE000ED08) + 4 * vector) | 1)
        uc.emu_start(STUB | 1, STUB + 2, count=100000)
        for r, v in zip(SAVED, keep): uc.reg_write(r, v)

    def turn(pc, n):                                             # n instructions, then the interrupts that are due
        uc.emu_start(pc | 1, 0, count=n)
        pc = uc.reg_read(A.UC_ARM_REG_PC)
        if not found and not uc.reg_read(A.UC_ARM_REG_PRIMASK) & 1:
            clock[0] += n
            if clock[0] >= 8000 and word(0xE000E010) & 3 == 3:
                clock[0] = 0
                interrupt(15)
            control = word(USART + 0xC)
            if control & 0x80 or rx and control & 0x20: interrupt(16 + 37)
        return pc

    clock = [0]
    sp, pc = struct.unpack_from('<II', image)
    uc.reg_write(A.UC_ARM_REG_SP, sp)
    while b'app running' not in sent:
        pc = turn(pc, 2000)
        if len(sent) > 5000: raise SystemExit('the firmware does not start here')
    for _ in range(200): pc = turn(pc, 2000)
    memory = [(m, uc.mem_read(*m)) for m in ((0x20000000, 0x10000), (0x40000000, 0x100000), (0xE0000000, 0x10000))]
    registers = [uc.reg_read(r) for r in SAVED + [A.UC_ARM_REG_PRIMASK]]
    start, results = pc, []
    for i in range(-1, tries):                                   # the same moment, the command a little later each time
        for (base, _), data in memory: uc.mem_write(base, bytes(data))
        for r, v in zip(SAVED + [A.UC_ARM_REG_PRIMASK], registers): uc.reg_write(r, v)
        pc = start
        found.clear(); rx.clear()
        last.update({'r6': uc.reg_read(R6), 'set at': None, 'before': None})
        if i < 0: hook = uc.hook_add(UC_HOOK_CODE, step)          # one try more, to see where r6 is set: much slower
        if i == 0: uc.hook_del(hook)
        if i < 1: uc.ctl_flush_tb()                               # code translated before knows nothing of the change
        for _ in range(max(i, 0) * 3): pc = turn(pc, 379)
        for byte in b'DIAG:RESET\r\n':                           # one byte every 87 us, about 4,000 instructions
            if word(DMA_CH4) & 1:                                 # the DMA puts it into the buffer
                size, left = 2048, word(DMA_CH4 + 4)
                uc.mem_write(word(DMA_CH4 + 12) + size - left, bytes([byte]))
                put(DMA_CH4 + 4, left - 1 or size)
            else: rx.append(byte)
            for _ in range(10):
                if not found: pc = turn(pc, 400)
        for _ in range(5000):
            if found: break
            pc = turn(pc, 2000)
        if i < 0: where = last['set at']
        else: results.append(found[0] if found else 'no reset')
    return results, where


for name in sys.argv[1:]:
    results, where = r6_at_reset(open(name, 'rb').read())
    print(name.split('/')[-1] + (f': r6 was last set at 0x{where:08X}' if where and where >= APP else ''))
    for r6 in sorted(set(results), key=str):
        print(f'    {results.count(r6):2} of {len(results)}: r6 = {r6}' + ('   <- the last pack ends after one byte' if r6 == 1 else ''))
