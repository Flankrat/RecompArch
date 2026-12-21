R"golden(mode none
 sha1-obj ok=1 out=24f8329f01d79112d43b2361595341765cb74ab2
  sha1-obj: creates=1 destroys=1 hashCalls=2 finishes=1
 sha1-hash ret=1 out=fb58109e98570faaa520ee08f7d7c8a243e73034
  sha1-hash: creates=1 destroys=1 hashCalls=1 finishes=1
 md5-hash ret=1 out=946edc6cb15349e11955113166ec97e2
  md5-hash: creates=1 destroys=1 hashCalls=1 finishes=1
 md5-file big.bin ret=1 out=946edc6cb15349e11955113166ec97e2
  md5-file: creates=1 destroys=1 hashCalls=4 finishes=1
 md5-file empty.bin ret=1 out=d41d8cd98f00b204e9800998ecf8427e
  md5-file: creates=1 destroys=1 hashCalls=0 finishes=1
 md5-file missing.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=0 destroys=0 hashCalls=0 finishes=0
mode create
 sha1-obj ok=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  sha1-obj: creates=0 destroys=0 hashCalls=0 finishes=0
 sha1-hash ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  sha1-hash: creates=0 destroys=0 hashCalls=0 finishes=0
 md5-hash ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-hash: creates=0 destroys=0 hashCalls=0 finishes=0
 md5-file big.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=0 destroys=0 hashCalls=0 finishes=0
 md5-file empty.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=0 destroys=0 hashCalls=0 finishes=0
 md5-file missing.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=0 destroys=0 hashCalls=0 finishes=0
mode hash1
 sha1-obj ok=1 out=fb58109e98570faaa520ee08f7d7c8a243e73034
  sha1-obj: creates=1 destroys=1 hashCalls=2 finishes=1
 sha1-hash ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  sha1-hash: creates=1 destroys=1 hashCalls=1 finishes=0
 md5-hash ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-hash: creates=1 destroys=1 hashCalls=1 finishes=0
 md5-file big.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=1 destroys=1 hashCalls=1 finishes=0
 md5-file empty.bin ret=1 out=d41d8cd98f00b204e9800998ecf8427e
  md5-file: creates=1 destroys=1 hashCalls=0 finishes=1
 md5-file missing.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=0 destroys=0 hashCalls=0 finishes=0
mode hash2
 sha1-obj ok=1 out=a9993e364706816aba3e25717850c26c9cd0d89d
  sha1-obj: creates=1 destroys=1 hashCalls=2 finishes=1
 sha1-hash ret=1 out=fb58109e98570faaa520ee08f7d7c8a243e73034
  sha1-hash: creates=1 destroys=1 hashCalls=1 finishes=1
 md5-hash ret=1 out=946edc6cb15349e11955113166ec97e2
  md5-hash: creates=1 destroys=1 hashCalls=1 finishes=1
 md5-file big.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=1 destroys=1 hashCalls=2 finishes=0
 md5-file empty.bin ret=1 out=d41d8cd98f00b204e9800998ecf8427e
  md5-file: creates=1 destroys=1 hashCalls=0 finishes=1
 md5-file missing.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=0 destroys=0 hashCalls=0 finishes=0
mode finish
 sha1-obj ok=1 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  sha1-obj: creates=1 destroys=1 hashCalls=2 finishes=1
 sha1-hash ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  sha1-hash: creates=1 destroys=1 hashCalls=1 finishes=1
 md5-hash ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-hash: creates=1 destroys=1 hashCalls=1 finishes=1
 md5-file big.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=1 destroys=1 hashCalls=4 finishes=1
 md5-file empty.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=1 destroys=1 hashCalls=0 finishes=1
 md5-file missing.bin ret=0 out=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
  md5-file: creates=0 destroys=0 hashCalls=0 finishes=0
)golden"
