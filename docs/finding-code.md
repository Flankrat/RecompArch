# How the build finds a game's code

Nobody writes down where a GameCube or Wii game's functions are. The build works it out from the
game's own files, on the player's PC (`tools/analyze.py`), so a disc nobody has tried works the
same way as one with a recipe. What it misses still runs: in the interpreter, until a piece for it
is compiled (`docs/fully-native.md`). So a miss costs speed and a wrong find costs a little too,
but neither makes a game play wrong.

A function cut in two by mistake goes on in its second half with a jump, so it does what it did
before. For that a jump backwards into another function lets a waiting interrupt in, as one inside
a function does (`tools/recomp.py` `_jump_to_function_address`): a loop can be spread over two
functions, and one that waits for what an interrupt handler writes would never end otherwise.

## Main program

`BoundaryAnalysis` cuts the code by what is certain: a function starts where a call goes, and ends
at a `blr`, a jump away or a table jump that no branch or switch case reaches past. Every word
belongs to some function, so nothing is left out; the question is only where the cuts are.
`CodeFinder` adds rules for what that gets wrong. Each came from comparing with games whose discs
carry their linker's map or a program with symbols:

| What went wrong | Why | The rule |
|---|---|---|
| Switches not read; their cases became functions, or weren't reachable at all | The table's address was made far above, or kept in a stack slot because the compiler ran out of registers (`printf`) | Follow the register's value back, through stack slots too, and accept the table only if every entry lies in the function |
| The same, when nothing in the code tells the address | It arrives as an argument | A run of data words that all point into that function is its table |
| A switch lost again in a later pass | The function was cut in between, away from where the address is made | A table once read stays read |
| A list of functions taken for one switch | Both load from a list and jump | With no stack frame open and no limit on the index (`cmplwi`) it is a call |
| Two functions as one | The first ends by jumping to the second, right behind it | A place after an ending that opens a stack frame is a function |
| Callbacks and threads not known | Only the code names them (`lis`/`addi`), never the data | Addresses made in code count where a function plainly begins: a frame is opened, or it is empty |
| One bogus number cut the N64 emulator's biggest function in Ocarina of Time into about 90 pieces | A constant like 0x80050000 also is the address of some word right after a jump | An address made in code alone is believed only where a frame opens or the function is empty |
| A tiny function of one `blr` | The compiler leaves a `blr` nothing reaches after a tail call | It belongs to the function before |

## Code modules

`.rel` and `.rso` files, those in archives of modules, and packed ones are recompiled for any load
address (`tools/rel_modules.py`; docs/adding-a-game.md, "Code modules"). For a module a game keeps
in a format of its own (encrypted, or in its own archive), the runtime waits at the SDK's `Link()`,
which gets every module as it was loaded, and saves it for the next build. `Link()` is found in any
game by what it does to a module (`tools/code_patterns.py`), whatever the SDK version.

## Measured (Dec 22 2026)

157 programs of more than 100 installed games, each with nothing but its own files, old rules against new.
"True" functions come from linker maps, leftover programs with symbols, and for Brawl the
decompilation's list.

| | Before | After |
|---|---|---|
| True functions found in 19 main programs (245,753) | 245,424 | 245,648 |
| Wrong starts there | 4,356 | 1,177 |
| Jumps through a table nobody could read, all programs | 375 | 256, nearly all lists of functions |
| Functions the interpreter had run in play, now not found (of 723) | 47 | 16 |
| Time for all main programs, one core | 336 s | 255 to 304 s |

- Of the 105 still missed, about 40 are the debugger stub every game carries and never runs, and
  about 25 are labels inside the exception code. Most of the 1,177 wrong starts are in the
  exception vectors, which a map lists as one piece, and entries into the compiler's
  register-saving routines, which really are called.
- The 16 places from play are no function starts: 10 are where an exception, a mod's hook or a
  jump back into a running function goes on, and the other 6 are in protected code whose calls
  carry data behind them.
- Modules: every function of the maps of Animal Crossing, The Wind Waker and Twilight Princess
  is found. Brawl's list has 608 more, all of them places where its own tool cut off a dead `blr`
  or a switch case.
