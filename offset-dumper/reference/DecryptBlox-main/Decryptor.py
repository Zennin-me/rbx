# Made with <3 by ravage

import collections
import concurrent.futures
import math
import struct
import time
import pefile
from unicorn import *
from unicorn.x86_const import *

# for this decryptor u need a deobfuscated hyperion
# with .data because normal hyperion doesnt have .data or mostly zeros
# for this i will use x4v's you can whatever dump you want that has .data

X4vDll = r'RobloxPlayerBeta_clean.bin'
Hyperion = r'RobloxPlayerBeta.dll'
Client = r'RobloxPlayerBeta.exe'
DecryptedOutput = r'RobloxPlayerBeta_decrypted.exe'
Misc = r'C:\Windows\System32\ntdll.dll'

# how it works is it fakes dep faults in kuedhandler every 0x800 bytes
# so hyperion decrypts 8 page chunk into Secret and writes the decrypted .text
# to robloxplayerbeta_decrypted.exe

#hyperion
Byfron = 0x22b200
ByfronOffset = 0x260000
ByfronSize = 0xf4ad76
Data = 0x210000
DataEnd = 0x260000
Tail = 0x11aa000
KuedHandler = 0x5ed0c0 # kiuserexceptionhadnelr
Start1 = 0x60a810
End1 = 0x60a8f8
SyscallCheck = 0x6464fb
RtlAlloc = 0xb3845f
RtlAlloc2 = 0xb38465
Ret1 = 0x1000

#client sections
ClientSize = 0x1000
Text = 0x600
TextRva = 0x1000
TextSize = 0x657bc00
TextEnd = 0x657c000
Size3 = 0x8000

#emulation
Dll = 0x180000000
Exe = 0x7ff6f81d0000
Secret = 0x2b1c3df0000
PageTable = 0x2b180000000
Heap = 0x3000000000
Stack = 0x0000001000000000
Teb = 0x0000002000000000
Peb = 0x0000002000010000
Ldr = 0x0000002000011000
Ntdll = 0x7ffced890000
KuserShared = 0x7ffe0000


def Emulation1(DecryptionArgs):
    BatchStart, BatchEnd = DecryptionArgs
    DataHyperion = open(X4vDll, 'rb').read()
    Hyperion2 = open(Hyperion, 'rb').read()
    Ravage = open(Client, 'rb').read()

    UcEngine = Uc(UC_ARCH_X86, UC_MODE_64)

    DllSize = (len(DataHyperion) + 0xFFF) & ~0xFFF
    UcEngine.mem_map(Dll, DllSize)
    UcEngine.mem_write(Dll, DataHyperion)
    UcEngine.mem_write(Dll + ByfronOffset, Hyperion2[Byfron:Byfron + ByfronSize])

    UcEngine.mem_map(Exe, 0x7000000)
    UcEngine.mem_write(Exe, Ravage[:ClientSize])
    UcEngine.mem_write(Exe + TextRva, Ravage[Text:Text + TextSize])

    UcEngine.mem_map(Secret, 0x7000000)
    UcEngine.mem_write(Secret + TextRva, Ravage[Text:Text + TextSize])

    UcEngine.mem_map(Stack, 0x100000)
    Ravasp = Stack + 0x80000

    UcEngine.mem_map(Teb, 0x20000)
    UcEngine.mem_write(Teb + 0x08, struct.pack('<Q', Stack + 0x100000))
    UcEngine.mem_write(Teb + 0x10, struct.pack('<Q', Stack))
    UcEngine.mem_write(Teb + 0x30, struct.pack('<Q', Teb))
    UcEngine.mem_write(Teb + 0x60, struct.pack('<Q', Peb))
    UcEngine.mem_write(Peb + 0x10, struct.pack('<Q', Exe))
    UcEngine.mem_write(Peb + 0x18, struct.pack('<Q', Ldr))

    NtdllPe = pefile.PE(Misc, fast_load=False)
    NtdllImg = NtdllPe.get_memory_mapped_image(ImageBase=Ntdll)
    NtdllSz = (len(NtdllImg) + 0xFFF) & ~0xFFF
    UcEngine.mem_map(Ntdll, NtdllSz)
    UcEngine.mem_write(Ntdll, NtdllImg)

    Entry1, Entry2, Entry3, Head1 = Ldr + 0x100, Ldr + 0x200, Ldr + 0x300, Ldr + 0x10
    UcEngine.mem_write(Head1, struct.pack('<QQ', Entry1, Entry3))

    def WriteLdrEntry(Addr, Flink, Blink, Base, Size, Name):
        WideName = Name.encode('utf-16le')
        StrAddr = Addr + 0x80
        UcEngine.mem_write(StrAddr, WideName + b'\x00\x00')
        UcEngine.mem_write(Addr, struct.pack('<QQ', Flink, Blink))
        UcEngine.mem_write(Addr + 0x30, struct.pack('<Q', Base))
        UcEngine.mem_write(Addr + 0x40, struct.pack('<I', Size))
        UcEngine.mem_write(Addr + 0x58, struct.pack('<HHIQ', len(WideName), len(WideName) + 2, 0, StrAddr))

    WriteLdrEntry(Entry1, Entry2, Head1, Exe, 0x9500000, 'RobloxPlayerBeta.exe')
    WriteLdrEntry(Entry2, Entry3, Entry1, Dll, 0x1200000, 'RobloxPlayerBeta.dll')
    WriteLdrEntry(Entry3, Head1, Entry2, Ntdll, 0x220000, 'ntdll.dll')

    UcEngine.mem_map(KuserShared, 0x1000)
    UcEngine.mem_write(KuserShared + 0x320, struct.pack('<Q', 123456))
    UcEngine.reg_write(UC_X86_REG_GS_BASE, Teb)

    UcEngine.mem_map(PageTable, 0x7000000)
    UcEngine.mem_map(Heap, 0x1000000)

    Heap1 = [Heap]
    MappedStubs = set()

    def HookUnmapped(UcInst, Access, Addr, Size, Value, UserArg):
        Page = Addr & ~0xFFF
        if Page not in MappedStubs:
            UcInst.mem_map(Page, 0x1000)
            if Access == UC_MEM_FETCH_UNMAPPED:
                UcInst.mem_write(Page, b'\xc3' * 0x1000)
            MappedStubs.add(Page)
        return True

    def HookSyscall(UcInst, UserArg):
        if UcInst.reg_read(UC_X86_REG_RIP) == Dll + SyscallCheck:
            UcInst.mem_write(UcInst.reg_read(UC_X86_REG_R9), b'\x00' * 8)
        UcInst.reg_write(UC_X86_REG_RAX, 0)

    def HookAlloc(UcInst, Addr, Size, UserArg):
        ReqSize = UcInst.reg_read(UC_X86_REG_R8)
        AllocSize = (ReqSize + 0xFFF) & ~0xFFF
        AllocAddr = Heap1[0]
        Heap1[0] += AllocSize + 0x1000
        UcInst.mem_write(AllocAddr, b'\x00' * AllocSize)
        UcInst.reg_write(UC_X86_REG_RAX, AllocAddr)
        UcInst.reg_write(UC_X86_REG_RIP, Dll + RtlAlloc2)

    def HookExt(UcInst, Addr, Size, UserArg):
        CurRsp = UcInst.reg_read(UC_X86_REG_RSP)
        RetTo = struct.unpack('<Q', UcInst.mem_read(CurRsp, 8))[0]
        UcInst.reg_write(UC_X86_REG_RSP, CurRsp + 8)
        UcInst.reg_write(UC_X86_REG_RIP, RetTo)
        UcInst.reg_write(UC_X86_REG_RAX, 0)

    UcEngine.hook_add(UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED | UC_HOOK_MEM_FETCH_UNMAPPED, HookUnmapped)
    UcEngine.hook_add(UC_HOOK_INSN, HookSyscall, None, 1, 0, UC_X86_INS_SYSCALL)
    UcEngine.hook_add(UC_HOOK_CODE, lambda UcInst, a, sz, ud: UcInst.mem_write(UcInst.reg_read(UC_X86_REG_RBP) + 0x480, struct.pack('<Q', Exe + TextRva)), None, Dll + Start1, Dll + Start1)
    UcEngine.hook_add(UC_HOOK_CODE, lambda UcInst, a, sz, ud: UcInst.mem_write(UcInst.reg_read(UC_X86_REG_RBP) + 0x480, struct.pack('<Q', Exe + TextEnd)), None, Dll + End1, Dll + End1)
    UcEngine.hook_add(UC_HOOK_CODE, HookAlloc, None, Dll + RtlAlloc, Dll + RtlAlloc)
    UcEngine.hook_add(UC_HOOK_CODE, HookExt, None, Ntdll, Ntdll + NtdllSz)

    A2 = bytearray(0x4D0)
    struct.pack_into('<I', A2, 0x30, 0x10001F)
    struct.pack_into('<H', A2, 0x38, 0x33)
    struct.pack_into('<H', A2, 0x42, 0x2B)
    struct.pack_into('<I', A2, 0x44, 0x10202)
    struct.pack_into('<Q', A2, 0x98, Stack + 0x90000)

    A1 = bytearray(0x98)
    struct.pack_into('<II', A1, 0x00, 0xC0000005, 0)
    struct.pack_into('<I', A1, 0x18, 2)
    struct.pack_into('<Q', A1, 0x20, 8)

    RetAddr = Dll + Ret1
    DataSnap = DataHyperion[Data:DataEnd]
    TailSnap = DataHyperion[Tail:]

    for Rva in range(BatchStart, BatchEnd, Size3):
        File3 = Text + (Rva - TextRva)
        First16 = Ravage[File3:File3 + 16]
        for Attempt in range(6):
            Heap1[0] = Heap
            UcEngine.mem_write(Dll + Data, DataSnap)
            UcEngine.mem_write(Dll + Tail, TailSnap)
            for Page in list(MappedStubs):
                UcEngine.mem_write(Page, b'\x00' * 0x1000)
            UcEngine.mem_write(Stack, b'\x00' * 0x100000)
            UcEngine.reg_write(UC_X86_REG_EFLAGS, 0x202)

            FaultVa = Exe + Rva
            struct.pack_into('<Q', A2, 0xF8, FaultVa)
            UcEngine.mem_write(Ravasp, bytes(A2))
            UcEngine.mem_write(Ravasp + 0x4D0, struct.pack('<IIII', 0xfffffb30, 0x4D0, 0xfffffb30, 0x4D0))
            struct.pack_into('<Q', A1, 0x10, FaultVa)
            struct.pack_into('<Q', A1, 0x28, FaultVa)
            UcEngine.mem_write(Ravasp + 0x4F0, bytes(A1))
            UcEngine.mem_write(Ravasp + 0x4F0 + 0xA0, struct.pack('<QQQQQ', FaultVa, 0x33, 0x10202, Stack + 0x90000, 0x2B))
            UcEngine.mem_write(Ravasp - 8, struct.pack('<Q', RetAddr))
            UcEngine.reg_write(UC_X86_REG_RSP, Ravasp - 8)
            UcEngine.reg_write(UC_X86_REG_RCX, Ravasp + 0x4F0)
            UcEngine.reg_write(UC_X86_REG_RDX, Ravasp)

            try:
                UcEngine.emu_start(Dll + KuedHandler, RetAddr, count=1000000) # do NOT set to 250000 will mak enecrypted cluster
            except UcError:
                pass
            if bytes(UcEngine.mem_read(Secret + Rva, 16)) != First16:
                break

    ChunkLen = min(BatchEnd, TextEnd + 0xC00) - BatchStart
    return BatchStart, bytes(UcEngine.mem_read(Secret + BatchStart, ChunkLen))


if __name__ == '__main__':
    StartTime = time.time()
    BatchSpan = Size3 * 400
    Batches = [(S, min(S + BatchSpan, TextEnd)) for S in range(TextRva, TextEnd, BatchSpan)]

    Ravage = bytearray(open(Client, 'rb').read())
    with concurrent.futures.ProcessPoolExecutor(max_workers=4) as Pool:
        for BatchStart, Chunk in Pool.map(Emulation1, Batches):
            File3 = Text + (BatchStart - TextRva)
            CopyLen = min(len(Chunk), TextSize - (BatchStart - TextRva))
            Ravage[File3:File3 + CopyLen] = Chunk[:CopyLen]
            print(f'Decrypted Batch {BatchStart:#x} in {time.time() - StartTime:.1f}s', flush=True)

    open(DecryptedOutput, 'wb').write(Ravage)

    def CalcEntropy(PageBytes): # https://metricgate.com/docs/entropy // if a page is above 7.2 its leikly encrypted
        Counts = collections.Counter(PageBytes)
        return -sum((N / len(PageBytes)) * math.log2(N / len(PageBytes)) for N in Counts.values())

    DecryptedText = Ravage[Text:Text + TextSize]
    EncryptedPages = sum(1 for Off in range(0, 0x657b000, 0x1000) if CalcEntropy(DecryptedText[Off:Off + 0x1000]) > 7.2)
    print(f'Finished decryptign!')
    print(f'Encrypted pages > 7.2: {EncryptedPages} / {0x657b000 // 0x1000}')


# hello ravage here this is only an experimental decryptor im willing to share with everybody you can improve it yourself this is only a base
# to make it actually very good u need to resolve entrypoint pdata int3s imports you can resolve pdata and imports at runtime and set entrypoint to 0x1000
# for int3's you can figure that one on your own peace
