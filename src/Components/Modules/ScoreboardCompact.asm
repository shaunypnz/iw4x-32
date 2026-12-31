option casemap:none

; IW4x-32: the two stubs behind the cg_scoreboardCompact hooks (ScoreboardCompact.cpp). Each one replaces
; exactly the stock bytes at a site of the pinned x64 image (sha256 76218b49...) and jumps back through a
; qword, so no register the game reads afterwards changes. With the switch off - the default - every stub
; runs the stock path: the 18-slot board renders the way the stock image does, byte for byte.

EXTERN IW4x32SbCompactDvar:QWORD

; The compact row's numbers (ScoreboardCompact.cpp and iw4x32/tools/check_scoreboard_compact.py agree):
; the item height 6 under the stock 4.0 gap every row keeps, so the compact pitch is 10.0. At the 1280x720
; client surface that is a 14.6 px pitch - the harness fixture measured 31 bands at 15 px for the 32-row
; board, and the row counter's window is [14, 64] px.

SB_COMPACT_ITEM equ 6
; The stock gap under every row is 4.0 (DAT_1403E2C90) - ml takes no real numbers here, so the two
; floats below are written as their bit patterns: 10.0f = 41200000h, 6.0f = 40C00000h.

; The pinned image's own global the advance stub reads (fixed image base, like every IW4x hook site).
; The limiter never addresses a global itself: the latch and the row cursor live in the moved, grown
; cg_s, and only the game's own (operand-table rewritten) instructions know where they are now.
SB_ROW_HEIGHT_PTR equ 1406BF928h  ; the board layout pointer; +0x10 is the item height (int, cg_scoreboardItemHeight)
SB_DVAR_CURRENT   equ 10h         ; dvar_t.current.integer: current is the first field after name/flags/type/modified

.data

; Where the advance stub jumps back: 0x1400E5227 "ADD RBX,0x38". The site's six bytes are ADDSS XMM6,XMM7
; and INC EDI; the hook swallows all of them and the stub replays them on its stock path.
IW4x32SbAdvance_Return   DQ 1400E5227h

; The stock limiter's continuation after the seven bytes the hook swallows ("MOVAPS XMM4,XMM2 / JNE stop /
; MOV ECX,[RDX]"): 0x1400E34DE, the cursor check and the fit test, untouched. The limiter's FIRST
; instruction - 0x1400E34D0 "CMP dword [latch],0" - is never touched either: IW4x32X64's operand table
; rewrites that displacement (the latch sits in the moved, grown cg_s), and its flags feed the stub's JNE.
IW4x32SbLimiter_Continue DQ 1400E34DEh

; The limiter's "no more rows" exit: 0x1400E34EB "XOR EAX,EAX / RET" - the stock jne target.
IW4x32SbLimiter_Stop     DQ 1400E34EBh

; The compact numbers the stubs load: the pitch (item + the stock 4.0 gap) and the row height itself.
IW4x32SbCompactPitch     DD 41200000h   ; 10.0f = compact item 6 + the stock 4.0 gap
IW4x32SbCompactItem      DD 40C00000h   ; 6.0f = the compact row height

.code

; The board's row advance, 0x1400E5221 (SITE_ADVANCE): "ADDSS XMM6,XMM7 / INC EDI". XMM6 carries the
; list's y; the row function returned it with the stock item height already added, and XMM7 is the stock
; 4.0 gap. With the switch on, the row steps by the compact pitch instead: the item height the board
; layout carries comes back out and the compact step goes in, so 32 rows run down the rect instead of
; latching at the stock few. With the switch off the stock pair runs unchanged.
IW4x32SbAdvance_Stub PROC
  mov         rax, qword ptr [IW4x32SbCompactDvar]
  test        rax, rax
  jz          short stock
  cmp         dword ptr [rax + SB_DVAR_CURRENT], 0
  je          short stock
  ; compact: y = y - itemHeight(layout) + (compact item + the stock 4.0 gap). The game's addresses are
  ; past 32 bits (image base 0x140000000), so they load through movabs - ml takes no disp32 for them.
  mov         rcx, SB_ROW_HEIGHT_PTR
  mov         r8d, dword ptr [rcx + 10h]
  cvtsi2ss    xmm0, r8d
  subss       xmm6, xmm0
  addss       xmm6, dword ptr [IW4x32SbCompactPitch]
  inc         edi
  jmp         qword ptr [IW4x32SbAdvance_Return]
stock:
  addss       xmm6, xmm7          ; the stock 4.0 gap, the instruction the hook swallowed
  inc         edi
  jmp         qword ptr [IW4x32SbAdvance_Return]
IW4x32SbAdvance_Stub ENDP

; The row limiter, hooked at 0x1400E34D7 (SITE_LIMITER) - right after the entry's "CMP latch,0", which
; IW4x32X64's operand table rewrites and whose flags still stand when the stub starts. Stock: "MOVAPS
; XMM4,XMM2 / JNE stop" (stop = 0x1400E34EB, return 0 while latched), then "MOV ECX,[RDX]" (the draw
; counter) and the cursor check plus the fit test "y + rowH <= top + rectH - 20" (rowH arrives in xmm3).
; The stub replays the three instructions it swallowed, and with the switch on replaces rowH with the
; compact row height before the stock body runs, so the fit test measures the compact row and the list
; runs to the rect's bottom. The latch, the cursor and the counter keep the stock meaning and the game's
; own (rewritten) addresses.
IW4x32SbLimiter_Stub PROC
  movaps      xmm4, xmm2                    ; the stock bytes the hook swallowed, in order
  jne         short stop                    ; the flags of the untouched CMP latch,0
  mov         ecx, dword ptr [rdx]
  mov         rax, qword ptr [IW4x32SbCompactDvar]
  test        rax, rax
  jz          short stock_body
  cmp         dword ptr [rax + SB_DVAR_CURRENT], 0
  je          short stock_body
  movss       xmm3, dword ptr [IW4x32SbCompactItem]
stock_body:
  jmp         qword ptr [IW4x32SbLimiter_Continue]
stop:
  jmp         qword ptr [IW4x32SbLimiter_Stop]
IW4x32SbLimiter_Stub ENDP

END
