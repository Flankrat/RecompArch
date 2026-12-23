; Written for RecompArch's tests: replaces two of its own instructions by DMA, then runs them.
        MVI #0x1804000,RA0              ; 0x06010000 / 4: the new words
        DMA D0,PRG,#2,+4
        MVI #patch,PC                   ; the DMA lands at `patch`, the program goes on behind this
        MOV #0,CT3
patch:  NOP
        NOP
        END
