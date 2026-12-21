R"golden(two-data: open=1 partoff=2000000 header=525453543031 fst=82/1c25f863 datadir=same
  raw 0/10 ok=1 72e53f15
  raw 40000/8 ok=1 3a5d9276
  raw 40ffc/8 ok=1 e46efb56
  raw 41100/8 ok=1 9be17165
  raw 40020/20 ok=1 226091f3
  part 0/10200 a140f011
  part tail 65caffd5
no-data: open=1 partoff=0 header=525453543031 fst=82/1c25f863 datadir=same
  raw 0/10 ok=1 72e53f15
  raw 40000/8 ok=1 c7ac21fc
  raw 40ffc/8 ok=1 e46efb56
  raw 41100/8 ok=1 9be17165
  raw 40020/20 ok=1 bc89d5cb
  part 0/10200 a140f011
  part tail 65caffd5
count-clipped: open=1 partoff=1230000 header=525453543031 fst=82/1c25f863 datadir=same
  raw 0/10 ok=1 72e53f15
  raw 40000/8 ok=1 0aca768f
  raw 40ffc/8 ok=1 9be17165
  raw 41100/8 ok=1 9be17165
  raw 40020/20 ok=1 0b2ae445
  part 0/10200 a140f011
  part tail 65caffd5
table-past-end: open=1 partoff=0 header=525453543031 fst=82/1c25f863 datadir=same
  raw 0/10 ok=1 72e53f15
  raw 40000/8 ok=1 138242ad
  raw 40ffc/8 ok=1 e46efb56
  raw 41100/8 ok=1 9be17165
  raw 40020/20 ok=1 0b2ae445
  part 0/10200 a140f011
  part tail 65caffd5
no-image: open=1 partoff=0 header=525453543031 fst=82/1c25f863 datadir=same
  raw 0/10 ok=0 69691905
  raw 40000/8 ok=0 9be17165
  raw 40ffc/8 ok=0 9be17165
  raw 41100/8 ok=0 9be17165
  raw 40020/20 ok=0 0b2ae445
  part 0/10200 a140f011
  part tail 65caffd5
iso-utf8: open=1 partoff=7700000 header=525453543031 fst=82/1c25f863 datadir=same
  raw 0/10 ok=1 72e53f15
  raw 40000/8 ok=1 8c20d055
  raw 40ffc/8 ok=1 e46efb56
  raw 41100/8 ok=1 9be17165
  raw 40020/20 ok=1 3bbe0170
  part 0/10200 a140f011
  part tail 65caffd5
iso-missing: open=1 partoff=0 header=525453543031 fst=82/1c25f863 datadir=same
  raw 0/10 ok=0 69691905
  raw 40000/8 ok=0 9be17165
  raw 40ffc/8 ok=0 9be17165
  raw 41100/8 ok=0 9be17165
  raw 40020/20 ok=0 0b2ae445
  part 0/10200 a140f011
  part tail 65caffd5
missing-a: 69691905
back-a: 40b65095
bypath b.bin ok=1 size=16 faeed615
bypath B.BIN ok=1 size=16 faeed615
bypath dir/a.bin ok=1 size=16 40b65095
bypath DIR/A.BIN ok=1 size=16 40b65095
bypath nothing.bin ok=0 size=0 811c9dc5
)golden"
