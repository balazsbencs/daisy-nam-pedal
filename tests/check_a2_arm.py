"""Check the actual Thumb kernels in a firmware ELF. Requires unicorn 2 and pyelftools."""
import random
import struct
import sys

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS
from unicorn import arm_const as arm

# Use the upper half for long histories, leaving space below the stack.
ARGS, WEIGHTS, Z, INPUT, OUTPUT, BIAS, TAPS, MIXIN = range(0x20000000, 0x20010000, 8192)
HISTORY = 0x20010000


class CortexM7:
    def __init__(self, path):
        cpu = self.cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        cpu.ctl_set_cpu_model(arm.UC_CPU_ARM_CORTEX_M7)
        cpu.mem_map(0, 65536)
        cpu.mem_map(0x20000000, 131072)
        cpu.reg_write(arm.UC_ARM_REG_C1_C0_2, 0xf00000)
        cpu.reg_write(arm.UC_ARM_REG_FPEXC, 1 << 30)
        with open(path, "rb") as stream:
            elf = ELFFile(stream)
            code = elf.get_section_by_name(".itcmram_text")
            cpu.mem_write(code["sh_addr"], code.data())
            self.functions = {s.name: s["st_value"] for s in
                              elf.get_section_by_name(".symtab").iter_symbols()
                              if s["st_value"] < 65536}

    def run(self, name, *args):
        address, = [v for k, v in self.functions.items() if name + "E" in k]
        self.put(ARGS, args, "i")
        self.cpu.reg_write(arm.UC_ARM_REG_R0, ARGS)
        self.cpu.reg_write(arm.UC_ARM_REG_LR, 0xff01)
        self.cpu.reg_write(arm.UC_ARM_REG_SP, 0x2001ff00)
        self.cpu.emu_start(address | 1, 0xff00, count=300000)
        assert self.cpu.reg_read(arm.UC_ARM_REG_PC) == 0xff00
        assert self.cpu.reg_read(arm.UC_ARM_REG_SP) == 0x2001ff00

    def put(self, address, data, kind="h"):
        self.cpu.mem_write(address, struct.pack(f"<{len(data)}{kind}", *data))

    def check(self, address, expected):
        actual = struct.unpack(f"<{len(expected)}h", self.cpu.mem_read(address, len(expected)*2))
        for index, value in enumerate(actual):
            assert value == expected[index], (hex(address), index, value, expected[index])


def samples(count, peak=32767):
    return [random.randint(-peak-1, peak) for _ in range(count)]


def sat(value):
    return max(-32768, min(32767, value))


def check_residual(cpu):
    weights, z, signal, bias = samples(64, 3600), samples(384), samples(384), samples(8)
    cpu.put(WEIGHTS, weights)
    cpu.put(Z, z)
    cpu.put(INPUT, signal)
    cpu.put(BIAS, bias, "i")
    # Shifted residuals saturate only after the sum. In the unshifted
    # path the dot product is saturated first, then QADD16 saturates again.
    for shift, kernel in enumerate(("l1x1_layer_qadd16_c13_48", "l1x1_layer_shift_p1_c13_48")):
        guard = samples(32)
        cpu.put(OUTPUT, samples(384) + guard)
        expected = []
        for frame in range(48):
            for out in range(8):
                acc = bias[out]
                for ch in range(8):
                    idx = 16*(out//2) + 4*(ch//2) + 2*(out%2) + ch%2
                    acc += z[8*frame + ch] * weights[idx]
                delta = acc >> 13
                residual = signal[8*frame + out] >> shift
                expected.append(sat(residual + (delta if shift else sat(delta))))
        cpu.run(kernel, WEIGHTS, Z, INPUT, OUTPUT, BIAS, 768)
        cpu.check(OUTPUT, expected + guard)


def check_conv(cpu, taps, dilation, mode, shift, name, frames=48, wrap=False):
    # A nonzero start in a compact ring exercises both positive and negative
    # address deltas. Each tap still has a contiguous mirrored frame window.
    capacity = (taps-1)*dilation + frames
    start = capacity - 2 if wrap else 0
    positions = [(start+k*dilation) % capacity for k in range(taps)]
    history = samples(capacity*8)
    if wrap:
        history += history[:frames*8]
    merged = name.startswith(("conv_layer_", "k6_compare_"))
    channels = 8 if merged else 2
    weights = samples(taps*8*channels, 500)
    x, bias, mix = samples(frames), samples(channels), samples(channels, 20000000)
    # Check untouched lanes and a guard quad beyond the output.
    head, z = samples((frames+4)*8), samples((frames+4)*8)
    cpu.put(WEIGHTS, weights)
    cpu.put(HISTORY, history)
    cpu.put(MIXIN, x)
    cpu.put(OUTPUT, head)
    cpu.put(Z, z)
    cpu.put(TAPS, [HISTORY + 16*pos for pos in positions], "i")
    variable = (taps == 15 and mode == 1) or name.endswith(("_var", "_edge"))
    shifts = (11, 13) if variable else (12, 12)
    if merged:
        cpu.put(BIAS, bias + mix, "i")
        cpu.run(name, WEIGHTS, TAPS, MIXIN, Z, OUTPUT, BIAS, BIAS+32, frames*16)
    else:
        cpu.run(name, WEIGHTS, TAPS, MIXIN, Z, OUTPUT, *bias, *mix, *shifts,
                shift, frames//4, mode)
    for frame in range(frames):
        for out in range(channels):
            acc = bias[out] + ((mix[out]*x[frame]) >> 16)
            for k, pos in enumerate(positions):
                for ch in range(8):
                    idx = 16*(taps*(out//2)+k) + 4*(ch//2) + 2*(out%2) + ch%2
                    acc += history[(frame+pos)*8 + ch] * weights[idx]
            if acc < 0:
                acc = (acc*42949673 + (1 << 31)) >> 32
            idx = frame*8 + out
            value = sat(acc >> shifts[out%2])
            if not name.startswith("conv_op_k6_last"):
                z[idx] = value
            if merged or taps == 15:
                if mode == 3:
                    head[idx] = (head[idx] + value) >> 1
                elif mode != 2:
                    head[idx] = sat(head[idx] + (value >> shift))
            elif mode == 1:
                head[idx] = value >> shift
            else:
                head[idx] = sat(head[idx] + (value >> shift))
    cpu.check(Z, z)
    cpu.check(OUTPUT, head)


def check_k6_paths(cpu):
    kernels = {
        "conv_op_k6_first_c12": 1, "conv_op_k6_edge": 1,
        "conv_op_k6_mid_c12": 0, "conv_op_k6_mid_var": 0,
        "conv_op_k6_last_c12": 2, "conv_op_k6_last_var": 2,
        "conv_layer_k6_c12_hnone": 2, "conv_layer_k6_c12_hshadd": 3,
    }
    for variant in ("base", "offset", "spread", "paired", "pipe8", "hnone"):
        name = "k6_compare_" + variant
        if any(name + "E" in symbol for symbol in cpu.functions):
            kernels[name] = 2
    for name, mode in kernels.items():
        for frames, stride, wrap in ((4, 1, False), (20, 17, True),
                                     (48, 41, True), (48, 101, False),
                                     (48, 239, True), (64, 7, False)):
            check_conv(cpu, 6, stride, mode, 4, name, frames, wrap)


if __name__ == "__main__":
    random.seed(20)
    machine = CortexM7(sys.argv[1])
    for _ in range(8):
        check_residual(machine)
    check_k6_paths(machine)
    for hshift in range(8):
        for stride in (1, 3, 7, 17, 41):
            check_conv(machine, 6, stride, 0, hshift, "conv_op_k6_mid_c12")
        for stride in (1, 13):
            for epilogue in range(4):
                check_conv(machine, 15, stride, epilogue, hshift, "conv_op_k15")
    print("Cortex-M7 1x1, K6 and K15 kernels matched the integer reference")
