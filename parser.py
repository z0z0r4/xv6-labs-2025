import argparse

class VA:
    def __init__(self, va_str: str):
        self.va = int(va_str, 16)

    def get_L2(self): return (self.va >> 30) & 0x1FF
    def get_L1(self): return (self.va >> 21) & 0x1FF
    def get_L0(self): return (self.va >> 12) & 0x1FF
    def offset(self): return self.va & 0xFFF
    def __repr__(self):
        return f"VA(va=0x{self.va:016x}, L2={self.get_L2()}, L1={self.get_L1()}, L0={self.get_L0()}, offset=0x{self.offset():03x})"
    @staticmethod
    def help():
        print("""Virtual Address - RISC-V Sv39
━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
Bit Layout: [38:30] L2 | [29:21] L1 | [20:12] L0 | [11:0] Offset

Each level index is 9 bits (0–511), offset is 12 bits (0–4095).
MAXVA = 0x4000000000 (bit 38 is sign-extension guard)

Page table walk: root[L2][L1][L0] → PTE → PA""")

class PTE:
    def __init__(self, str: str):
        self.pte = int(str, 16)

    def is_valid(self):
        return (self.pte & (1 << 0)) != 0

    def is_readable(self):
        return (self.pte & (1 << 1)) != 0

    def is_writable(self):
        return (self.pte & (1 << 2)) != 0

    def is_executable(self):
        return (self.pte & (1 << 3)) != 0

    def is_user(self):
        return (self.pte & (1 << 4)) != 0

    def get_flags(self) -> str:
        return f"V:{int(self.is_valid())} R:{int(self.is_readable())} W:{int(self.is_writable())} X:{int(self.is_executable())} U:{int(self.is_user())}"
    
    def get_pa(self):
        return (self.pte >> 10) << 12

    def is_leaf(self):
        return self.is_readable() or self.is_writable() or self.is_executable()

    def __repr__(self):
        return f"PTE(pte=0x{self.pte:016x}, flags={self.get_flags()}, pa=0x{self.get_pa():016x}, is_leaf={self.is_leaf()})"
    
    @staticmethod
    def help():
        print("""PTE (Page Table Entry) - RISC-V Sv39
━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
Bit Layout: [63:54] Reserved | [53:10] PPN | [9:0] Flags

Flags (bit 9:0):
Bit 0  V   Valid
Bit 1  R   Readable
Bit 2  W   Writable
Bit 3  X   Executable
Bit 4  U   User accessible
Bit 5  G   Global
Bit 6  A   Accessed
Bit 7  D   Dirty
Bit 8-9 RSW Reserved for OS

Leaf vs Non-leaf:
R|W|X == 0  → non-leaf, PPN points to next-level page table
R|W|X != 0  → leaf, PPN points to physical page

Physical Address = PPN << 12""")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Parse a PTE or VA string.")
    group = parser.add_mutually_exclusive_group(required=False)
    group.add_argument("-pte", type=str, help="PTE hex string (e.g., 0x00000000217cd001)")
    group.add_argument("-va", type=str, help="VA hex string (e.g., 0x0000003fc0000000)")
    parser.add_argument("--explain", choices=["pte", "va"],
                        help="Print detailed explanation of PTE or VA format")
    args = parser.parse_args()

    if args.explain:
        if args.explain == "pte":
            PTE.help()
        else:
            VA.help()
    elif args.pte:
        print(PTE(args.pte))
    elif args.va:
        print(VA(args.va))
    else:
        parser.print_help()