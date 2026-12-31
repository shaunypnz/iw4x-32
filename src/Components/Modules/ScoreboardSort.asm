option casemap:none

; IW4x-32: the stub behind the cg_scoreboardCompact row-sort hook (ScoreboardSort.cpp). It replaces exactly
; the stock bytes at the scoreboard draw's entry (0x1400E4800, pinned image sha256 76218b49...) and jumps
; back through a qword, so no register the game reads afterwards changes. With the switch off - the default -
; the stub runs the stock path: the 18-slot board keeps the server's row order, byte for byte.

EXTERN IW4x32SbCompactDvar:QWORD
EXTERN IW4x32SbSortRows:PROC

; dvar_t.current.integer: current is the first field after name/flags/type/modified (as in ScoreboardCompact.asm).
SB_DVAR_CURRENT   equ 10h

.data

; Where the stub jumps back: 0x1400E480B, the draw's untouched "CMP dword [numScores],0". The hook swallows
; the entry's first five bytes (MOV RAX,RSP / PUSH RDI / the first byte of SUB RSP,0x80); the stub replays
; all eleven bytes of the prologue and continues here.
IW4x32SbSort_Return   DQ 1400E480Bh

.code

; The scoreboard draw's entry, 0x1400E4800 (SITE_DRAW). Stock: "MOV RAX,RSP / PUSH RDI / SUB RSP,0x80" (11
; bytes), then "CMP dword [numScores],0". The stub replays the eleven bytes the hook's five swallow a part of,
; sorts the row list when the compact switch is on, and continues at the CMP. The sort reads the row count and
; the row list through the game's own (operand-table rewritten) references, so it works on the stock layout and
; the moved, grown one alike; the stub itself touches no global of the game's.
IW4x32SbSort_Stub PROC
  push        rdi                       ; the stock bytes, MOV RAX,RSP but for (it is done last, at cont):
  sub         rsp, 80h                  ;   PUSH RDI / SUB RSP,0x80 (the hook ate the SUB's first byte)
  mov         rax, qword ptr [IW4x32SbCompactDvar]
  test        rax, rax
  jz          short cont
  cmp         dword ptr [rax + SB_DVAR_CURRENT], 0
  je          short cont
  ; The draw's arguments are live past this point - ECX the local client, XMM1 the board's alpha - and the C
  ; sort may change both. RSP is a multiple of 16 here (the caller's CALL, one push, 80h); one push and 38h
  ; keep it one: 20h bytes the callee may write in, then XMM1.
  push        rcx
  sub         rsp, 38h
  movaps      xmmword ptr [rsp + 20h], xmm1
  call        IW4x32SbSortRows          ; team first, score descending inside a team (ScoreboardSort.cpp)
  movaps      xmm1, xmmword ptr [rsp + 20h]
  add         rsp, 38h
  pop         rcx
cont:
  ; RAX is the entry's RSP to the game: it saves RSI and XMM6 to XMM9 through it (0x1400E4827 and on). Left at
  ; the dvar's address, the first of those was a write into the dvar and the second a crash (v3.9).
  lea         rax, [rsp + 88h]
  jmp         qword ptr [IW4x32SbSort_Return]
IW4x32SbSort_Stub ENDP

END