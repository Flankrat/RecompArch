R"golden(mode of 0 wide chars
  fopen mode len=0 bytes=00
  _wfopen file=0
  fopen mode len=0 bytes=00
  _wfopen_s rc=22 file=0
mode of 1 wide chars
  fopen mode len=1 bytes=7200
  _wfopen file=1
  fopen mode len=1 bytes=7200
  _wfopen_s rc=0 file=1
mode of 2 wide chars
  fopen mode len=2 bytes=726200
  _wfopen file=1
  fopen mode len=2 bytes=726200
  _wfopen_s rc=0 file=1
mode of 3 wide chars
  fopen mode len=3 bytes=722b6200
  _wfopen file=1
  fopen mode len=3 bytes=722b6200
  _wfopen_s rc=0 file=1
mode of 4 wide chars
  fopen mode len=4 bytes=72622b6500
  _wfopen file=1
  fopen mode len=4 bytes=72622b6500
  _wfopen_s rc=0 file=1
mode of 5 wide chars
  fopen mode len=5 bytes=72622c636300
  _wfopen file=1
  fopen mode len=5 bytes=72622c636300
  _wfopen_s rc=0 file=1
mode of 6 wide chars
  fopen mode len=6 bytes=72622c63637300
  _wfopen file=1
  fopen mode len=6 bytes=72622c63637300
  _wfopen_s rc=0 file=1
mode of 7 wide chars
  fopen mode len=7 bytes=72622c6363733d00
  _wfopen file=0
  fopen mode len=7 bytes=72622c6363733d00
  _wfopen_s rc=22 file=0
mode of 8 wide chars
  fopen mode len=7 bytes=72622c6363733d00
  _wfopen file=0
  fopen mode len=7 bytes=72622c6363733d00
  _wfopen_s rc=22 file=0
mode of 9 wide chars
  fopen mode len=7 bytes=72622c6363733d00
  _wfopen file=0
  fopen mode len=7 bytes=72622c6363733d00
  _wfopen_s rc=22 file=0
mode of 10 wide chars
  fopen mode len=7 bytes=72622c6363733d00
  _wfopen file=0
  fopen mode len=7 bytes=72622c6363733d00
  _wfopen_s rc=22 file=0
mode of 14 wide chars
  fopen mode len=7 bytes=7262585858585800
  _wfopen file=1
  fopen mode len=7 bytes=7262585858585800
  _wfopen_s rc=0 file=1
mode of 12 wide chars
  fopen mode len=7 bytes=6162636465666700
  _wfopen file=1
  fopen mode len=7 bytes=6162636465666700
  _wfopen_s rc=0 file=1
embedded terminator after 2
  fopen mode len=2 bytes=726200
  _wfopen file=1
  fopen mode len=2 bytes=726200
  _wfopen_s rc=0 file=1
wide chars above 0x7F
  fopen mode len=3 bytes=72e96200
  _wfopen file=1
  fopen mode len=3 bytes=72e96200
  _wfopen_s rc=0 file=1
ten chars, limit 7
  fopen mode len=7 bytes=7262313233343500
  _wfopen file=1
  fopen mode len=7 bytes=7262313233343500
  _wfopen_s rc=0 file=1
)golden"
