; Written for RecompArch's tests: four points times a 3x4 matrix of 16.16 numbers.
; Bank 0: the matrix by rows (12 words). Bank 1: each point three times as x, y, z, 1.0 (48 words).
; Bank 2: the 12 results. A product has 48 bits; ALH is it shifted right by 16.
        MVI #3,LOP
        MOV #0,CT1
        MOV #0,CT2
        MOV #point,TOP
point:  MOV #0,CT0
        MOV MC0,X | CLR A | MOV MC1,Y
        MOV MUL,P | MOV MC0,X | MOV MC1,Y
        AD2 | MOV MUL,P | MOV MC0,X | MOV ALU,A | MOV MC1,Y
        AD2 | MOV MUL,P | MOV MC0,X | MOV ALU,A | MOV MC1,Y
        AD2 | MOV MUL,P | MOV ALU,A
        AD2 | MOV ALH,MC2
        MOV MC0,X | CLR A | MOV MC1,Y
        MOV MUL,P | MOV MC0,X | MOV MC1,Y
        AD2 | MOV MUL,P | MOV MC0,X | MOV ALU,A | MOV MC1,Y
        AD2 | MOV MUL,P | MOV MC0,X | MOV ALU,A | MOV MC1,Y
        AD2 | MOV MUL,P | MOV ALU,A
        AD2 | MOV ALH,MC2
        MOV MC0,X | CLR A | MOV MC1,Y
        MOV MUL,P | MOV MC0,X | MOV MC1,Y
        AD2 | MOV MUL,P | MOV MC0,X | MOV ALU,A | MOV MC1,Y
        AD2 | MOV MUL,P | MOV MC0,X | MOV ALU,A | MOV MC1,Y
        AD2 | MOV MUL,P | MOV ALU,A
        BTM
        AD2 | MOV ALH,MC2               ; runs before the jump back
        ENDI
