R"golden(countof ok, forceinline 42
rotl(0x80000001,0)=80000001 rotl(0x12345678,0)=12345678
rotl(0x80000001,1)=00000003 rotl(0x12345678,1)=2468acf0
rotl(0x80000001,4)=00000018 rotl(0x12345678,4)=23456781
rotl(0x80000001,31)=c0000000 rotl(0x12345678,31)=091a2b3c
rotl(0x80000001,32)=80000001 rotl(0x12345678,32)=12345678
rotl(0x80000001,33)=00000003 rotl(0x12345678,33)=2468acf0
rotl(0x80000001,63)=c0000000 rotl(0x12345678,63)=091a2b3c
rotl(0x80000001,64)=80000001 rotl(0x12345678,64)=12345678
rotl(0x80000001,-1)=c0000000 rotl(0x12345678,-1)=091a2b3c
rotl(0x80000001,-31)=00000003 rotl(0x12345678,-31)=2468acf0
rotl(0x80000001,-32)=80000001 rotl(0x12345678,-32)=12345678
bswap16 3412 ff00 00ff
bswap32 78563412 010000ff
bswap64 efcdab8967452301 01000000000000ff
strcpy_s fit rc=0 bytes=6162630000000000
strcpy_s trunc rc=0 bytes=6162636465666700
strcpy_s nullsrc rc=22 bytes=00aaaaaaaaaaaaaa
strcpy_s size0 rc=22 bytes=aaaaaaaaaaaaaaaa
strcpy_s nulldst rc=22
strcpy_s array rc=0 bytes=7879000000000000
strcpy_s size1 rc=0 bytes=00aaaaaaaaaaaaaa
strncpy_s count3 rc=0 bytes=61626300aaaaaaaa
strncpy_s trunc rc=0 bytes=6162636465666700
strncpy_s count0 rc=0 bytes=00aaaaaaaaaaaaaa
strncpy_s nullsrc rc=22 bytes=00aaaaaaaaaaaaaa
strncpy_s size0 rc=22 bytes=aaaaaaaaaaaaaaaa
strncpy_s nulldst rc=22
stricmp 0 -1 1 strnicmp 0 -1
fopen_s write rc=0 file=1
fopen_s missing rc=2 file=0
_wfopen rb 1
_wfopen long mode 1
_wfopen r+b 1
_wfopen_s rc=0 file=1
_wfopen_s missing rc=2 file=0
_fsopen 1 share=0
fseeki64 0 tell 5000000000; end-1 0 tell 4
gmtime_s 0 2023-11-14 22:13:20 localtime_s 0
mkgmtime 1700000000
)golden"
