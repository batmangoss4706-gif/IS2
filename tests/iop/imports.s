# Import tables: { 0x41E00000, 0, version, name[8], stubs "jr ra; addiu zero, zero, index", 0, 0 }
    .set noreorder
    .text
.macro lib name
    .word 0x41E00000, 0, 0x204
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
    fn GetThreadId, 20
    fn SleepThread, 24
    fn GetThreadCurrentPriority, 42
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
    fn setjmp, 4
    fn longjmp, 5
    end
    lib vblank
    fn RegisterVblankHandler, 8
    fn ReleaseVblankHandler, 9
    end
    lib cdvdman
    fn sceCdRead, 6
    fn sceCdSync, 11
    fn sceCdGetError, 8
    fn sceCdGetToc, 9
    fn sceCdDiskReady, 13
    fn sceCdNop, 46
    fn sceCdstm0Cb, 48
    fn sceCdSC, 50
    fn sceCdRE, 114
    fn sceCdCallback, 37
    fn sceCdReadClock, 24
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
    lib timrman
    fn AllocHardTimer, 4
    fn FreeHardTimer, 6
    fn SetTimerMode, 7
    fn GetTimerStatus, 8
    fn GetTimerCounter, 10
    fn SetTimerCompare, 11
    fn GetHardTimerIntrCode, 16
    end
    lib intrman
    fn RegisterIntrHandler, 4
    fn EnableIntr, 6
    fn DisableIntr, 7
    fn CpuInvokeInKmode, 14
    fn CpuSuspendIntr, 17
    fn CpuResumeIntr, 18
    end
    lib dmacman
    fn dmac_ch_set_madr, 4
    fn dmac_ch_get_madr, 5
    end
    lib sio2man
    fn sio2_pad2_transfer_init, 61
    fn sio2_transfer2, 51
    fn sio2_transfer_reset3, 62
    fn sio2_stat6c_get, 6
    end
    lib modload
    fn GetModuleIdList, 16
    fn ReferModuleStatus, 17
    end
    lib thevent
    fn CreateEventFlag, 4
    fn WaitEventFlag, 10
    fn PollEventFlag, 11
    end
    lib sifcmd
    fn sceSifRegisterRpc, 17
    fn sceSifSetRpcQueue, 19
    fn sceSifGetNextRequest, 20
    fn sceSifExecRequest, 21
    end
