; Written for RecompArch's tests: adds up 16 words of work RAM and writes the total to work RAM.
        MVI #0x1804000,RA0              ; 0x06010000 / 4
        MVI #0x1805000,WA0              ; 0x06014000 / 4
        MOV #0,CT0
        DMA D0,M0,#16,+4
wait:   JMP T0,wait                     ; until the DMA is done
        NOP
        MOV #0,CT0
        MVI #15,LOP
        CLR A | MOV #0,PL
        LPS
        ADD | MOV MC0,P | MOV ALU,A     ; 16 times; the last word is still in P then
        MOV #0,CT1
        ADD | MOV ALL,MC1
        MOV #0,CT1
        DMA M1,D0,#1,+4
        END
