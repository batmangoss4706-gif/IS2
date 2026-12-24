# Import tables: { 0x41E00000, 0, version, name[8], stubs "jr ra; addiu zero, zero, index", 0, 0 }
    .set noreorder
    .text
.macro lib name
    .word 0x41E00000, 0, 0x101
1:  .ascii "\name"
    .space 8-(.-1b)
.endm
.macro fn sym, n
    .globl \sym
\sym:
    .word 0x03E00008, 0x24000000 | \n
.endm
.macro end
    .word 0, 0
.endm
    lib thbase
    fn CreateThread, 4
    fn StartThread, 6
    fn DelayThread, 33
    fn SetAlarm, 35
    fn CancelAlarm, 37
    end
    lib thmsgbx
    fn CreateMbx, 4
    fn SendMbx, 6
    fn ReceiveMbx, 8
    fn PollMbx, 9
    end
    lib thfpool
    fn CreateFpl, 4
    fn AllocateFpl, 6
    fn pAllocateFpl, 7
    fn FreeFpl, 9
    end
    lib thvpool
    fn CreateVpl, 4
    fn DeleteVpl, 5
    fn pAllocateVpl, 7
    fn FreeVpl, 9
    end
    lib heaplib
    fn CreateHeap, 4
    fn DeleteHeap, 5
    fn AllocHeapMemory, 6
    fn FreeHeapMemory, 7
    fn HeapTotalFreeSize, 8
    end
    lib stdio
    fn printf, 4
    end
    lib sysclib
    fn strtok, 35
    end
    lib vblank
    fn RegisterVblankHandler, 8
    fn ReleaseVblankHandler, 9
    end
    lib cdvdman
    fn sceCdRead, 6
    fn sceCdCallback, 37
    fn sceCdStInit, 56
    fn sceCdStRead, 57
    fn sceCdStStart, 59
    end
    lib ioman
    fn open, 4
    fn close, 5
    fn read, 6
    fn lseek, 8
    fn AddDrv, 20
    fn DelDrv, 21
    end
