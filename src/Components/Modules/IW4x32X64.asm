option casemap:none

; IW4x-32: the stubs behind the hooks of src/Game/IW4x32X64Engine.hpp (HOOKS). Each one replaces exactly the
; instructions its row pins and jumps back through a qword, so no register the game reads afterwards changes.

EXTERN IW4x32X64_NeedSnapshot:BYTE
EXTERN IW4x32X64_NeedSnapshotBytes:DWORD
EXTERN IW4x32X64_LayoutClients:DWORD
EXTERN IW4x32X64_ModelBits:DWORD
EXTERN IW4x32X64_ModelBitsHigh:DWORD

; IW4x32: 128 does not fit a byte. Every wide slot / actor / entity count a stub below needs comes from one of
; these cells - SetLayout() keeps them at the stock 18 / 26 / 0x2EB0 while the server runs the stock layout
; and at our 128 / 136 / 0x14C00 / 132 in the iw4x32 layout (gen_x64_engine.py's WIDE_ROWS: the stock/wide pair
; per row, image-pinned), so a stock-mode stub computes exactly what the instruction it replaced computed.
; (Names match Components::IW4x32X64's g_Cells[].) The two cells a 64-bit register reads are QWORD: the free
; loop's holds the g_entities byte offset of the first entity past the players (up to 128 * 0x298) and the
; corpse base rides into a 64-bit row multiply.
EXTERN IW4x32X64_Cell_body_clone:DWORD
EXTERN IW4x32X64_Cell_free_client_loop:QWORD
EXTERN IW4x32X64_Cell_scr_spectate:DWORD
EXTERN IW4x32X64_Cell_scr_clientnum_le:DWORD
EXTERN IW4x32X64_Cell_archive_write:DWORD
EXTERN IW4x32X64_Cell_archive_read:DWORD
EXTERN IW4x32X64_Cell_player_ent:DWORD
EXTERN IW4x32X64_Cell_crosshair_hit:DWORD
EXTERN IW4x32X64_Cell_corpse_actor:DWORD
EXTERN IW4x32X64_Cell_actor_player:DWORD
EXTERN IW4x32X64_Cell_stride_n:QWORD
EXTERN IW4x32X64_Cell_corpse_base:QWORD

G_ENTITIES          equ 1418679C0h  ; gentity_s g_entities[2048]
GENTITY_SIZE        equ 298h
GENTITY_INUSE       equ 103h        ; r.inuse
GENTITY_CLIENT      equ 158h        ; gclient_s* client
PS_GROUNDENTITYNUM  equ 19Ch        ; client->ps.groundEntityNum
ENTITYNUM_NONE      equ 7FFh

.data

IW4x32X64_FreeEntity_Return       DQ 1401ABAC8h
IW4x32X64_NeedSnapshotClear_Return DQ 1402400DFh
IW4x32X64_NeedSnapshotSet_Return  DQ 14024020Ah
IW4x32X64_NeedSnapshotTest_Return DQ 14024042Dh

; where the wide stubs below jump back, and where the branch they replay jumps when taken (va + swallowed
; length, and the stock branch target - iw4x32x64_layout.py checks both against the image on every build)
IW4x32X64_BodyClone_Return         DQ 1401AC556h
IW4x32X64_FreeLoop_Return          DQ 1401ABB17h
IW4x32X64_FreeLoop_Taken           DQ 1401ABAD1h
IW4x32X64_Spectate_Return          DQ 1401639CEh
IW4x32X64_Spectate_Taken           DQ 1401639D3h
IW4x32X64_ClientnumLe_Return       DQ 14017EFC5h
IW4x32X64_ClientnumLe_Taken        DQ 14017EFCAh
IW4x32X64_ArchiveW_Return          DQ 14018CEE9h
IW4x32X64_ArchiveW_Taken           DQ 14018CE9Eh
IW4x32X64_ArchiveR_Return          DQ 14018D298h
IW4x32X64_ArchiveR_Taken           DQ 14018D2ACh
IW4x32X64_PlayerEnt_Return         DQ 1400C1B10h
IW4x32X64_Crosshair_Return         DQ 1400D25DBh
IW4x32X64_Crosshair_Taken          DQ 1400D2768h
IW4x32X64_CorpseActor_Return       DQ 1400CE9C8h
IW4x32X64_ActorPlayer1_Return      DQ 1400CEA66h
IW4x32X64_ActorPlayer1_Taken       DQ 1400CEAADh
IW4x32X64_ActorPlayer2_Return      DQ 1400CEAFFh
IW4x32X64_ActorPlayer2_Taken       DQ 1400CEB26h
IW4x32X64_Stride1_Return           DQ 1400CCF4Eh
IW4x32X64_Stride2_Return           DQ 1400CEA19h
IW4x32X64_Stride3_Return           DQ 1400CEBAEh
IW4x32X64_Corpse1_Return           DQ 1400D3423h
IW4x32X64_Corpse2_Return           DQ 1400DF9AFh
IW4x32X64_Corpse3_Return           DQ 1400EA5B0h
IW4x32X64_Corpse4_Return           DQ 1400EADBFh

.code

; G_FreeEntity 0x1401AB864..0x1401ABAC8: eighteen unrolled copies of
;   if (g_entities[i].r.inuse && g_entities[i].client->ps.groundEntityNum == ent->s.number)
;       g_entities[i].client->ps.groundEntityNum = ENTITYNUM_NONE;
; for i = 0..17. ebx holds the freed entity's number. Here: the same for every client slot of the layout.
IW4x32X64_FreeEntityClients_Stub PROC
  push        rcx
  push        rdx
  mov         rcx, G_ENTITIES
  mov         edx, dword ptr [IW4x32X64_LayoutClients]

next_client:
  cmp         byte ptr [rcx + GENTITY_INUSE], 0
  je          skip
  mov         rax, qword ptr [rcx + GENTITY_CLIENT]
  test        rax, rax
  je          skip
  cmp         dword ptr [rax + PS_GROUNDENTITYNUM], ebx
  jne         skip
  mov         dword ptr [rax + PS_GROUNDENTITYNUM], ENTITYNUM_NONE

skip:
  add         rcx, GENTITY_SIZE
  dec         edx
  jnz         next_client

  pop         rdx
  pop         rcx
  jmp         qword ptr [IW4x32X64_FreeEntity_Return]
IW4x32X64_FreeEntityClients_Stub ENDP

; SV_SendClientMessages: needsSnapshot[18] lives on the stack at [rsp+28h]. It becomes a global of PLAYERS.
;   lea rcx, [rsp+28h]  (r8d = 18 already)  ->  memset(IW4x32X64_NeedSnapshot, 0, PLAYERS)
IW4x32X64_NeedSnapshotClear_Stub PROC
  lea         rcx, [IW4x32X64_NeedSnapshot]
  mov         r8d, dword ptr [IW4x32X64_NeedSnapshotBytes] ; the array's own size: a number here once cleared 32 bytes too many
  jmp         qword ptr [IW4x32X64_NeedSnapshotClear_Return]
IW4x32X64_NeedSnapshotClear_Stub ENDP

;   mov byte ptr [rsp+rsi+28h], 1
IW4x32X64_NeedSnapshotSet_Stub PROC
  push        rcx
  lea         rcx, [IW4x32X64_NeedSnapshot]
  mov         byte ptr [rcx + rsi], 1
  pop         rcx
  jmp         qword ptr [IW4x32X64_NeedSnapshotSet_Return]
IW4x32X64_NeedSnapshotSet_Stub ENDP

;   cmp byte ptr [rsp+rax+28h], 0     (the je after it reads the flags: lea/pop/jmp leave them alone)
IW4x32X64_NeedSnapshotTest_Stub PROC
  push        rcx
  lea         rcx, [IW4x32X64_NeedSnapshot]
  cmp         byte ptr [rcx + rax], 0
  pop         rcx
  jmp         qword ptr [IW4x32X64_NeedSnapshotTest_Return]
IW4x32X64_NeedSnapshotTest_Stub ENDP

; ---- the wide rows (a count of 128 / 132 no byte field can hold) -------------------------------------------
; Each stub replaces the instruction pair its HOOKS row pins, reads the count from its cell, and replays the
; second instruction verbatim, so what runs afterwards is exactly the stock code path. lea/add/sub keep the
; stock instruction's flag behaviour: none of these pairs sets flags the following code reads (lea, movsxd and
; imul never do; the cmp stubs set them the same way the stock cmp did).

; G_InitGame body clone: lea eax, [rdx + 18] / movsxd rcx, eax  (eax = 18 + level.currentPlayerClone)
IW4x32X64_Stub_BodyClone PROC
  mov         eax, dword ptr [IW4x32X64_Cell_body_clone]
  add         eax, edx
  movsxd      rcx, eax
  jmp         qword ptr [IW4x32X64_BodyClone_Return]
IW4x32X64_Stub_BodyClone ENDP

; G_FreeEntity: cmp rdi, g_entities bytes for 18 clients / jl loop
IW4x32X64_Stub_FreeLoop PROC
  cmp         rdi, qword ptr [IW4x32X64_Cell_free_client_loop]
  jl          short taken
  jmp         qword ptr [IW4x32X64_FreeLoop_Return]
taken:
  jmp         qword ptr [IW4x32X64_FreeLoop_Taken]
IW4x32X64_Stub_FreeLoop ENDP

; GScr setClientField: cmp edx, 18 / jbe ok (clientnum + 1 <= 18)
IW4x32X64_Stub_Spectate PROC
  cmp         edx, dword ptr [IW4x32X64_Cell_scr_spectate]
  jbe         short taken
  jmp         qword ptr [IW4x32X64_Spectate_Return]
taken:
  jmp         qword ptr [IW4x32X64_Spectate_Taken]
IW4x32X64_Stub_Spectate ENDP

; GSC builtin: cmp eax, 18 / jbe ok (clientnum <= 18)
IW4x32X64_Stub_ClientnumLe PROC
  cmp         eax, dword ptr [IW4x32X64_Cell_scr_clientnum_le]
  jbe         short taken
  jmp         qword ptr [IW4x32X64_ClientnumLe_Return]
taken:
  jmp         qword ptr [IW4x32X64_ClientnumLe_Taken]
IW4x32X64_Stub_ClientnumLe ENDP

; archive write: cmp ebp, 18 / jbe ok
IW4x32X64_Stub_ArchiveW PROC
  cmp         ebp, dword ptr [IW4x32X64_Cell_archive_write]
  jbe         short taken
  jmp         qword ptr [IW4x32X64_ArchiveW_Return]
taken:
  jmp         qword ptr [IW4x32X64_ArchiveW_Taken]
IW4x32X64_Stub_ArchiveW ENDP

; archive read: cmp edi, 18 / jbe ok
IW4x32X64_Stub_ArchiveR PROC
  cmp         edi, dword ptr [IW4x32X64_Cell_archive_read]
  jbe         short taken
  jmp         qword ptr [IW4x32X64_ArchiveR_Return]
taken:
  jmp         qword ptr [IW4x32X64_ArchiveR_Taken]
IW4x32X64_Stub_ArchiveR ENDP

; cg: cmp r12d, 18 / cmovl ebx, r13d (entnum < 18 is a player)
IW4x32X64_Stub_PlayerEnt PROC
  cmp         r12d, dword ptr [IW4x32X64_Cell_player_ent]
  cmovl       ebx, r13d
  jmp         qword ptr [IW4x32X64_PlayerEnt_Return]
IW4x32X64_Stub_PlayerEnt ENDP

; cg crosshair: cmp ebx, 18 / jae not-a-player
IW4x32X64_Stub_Crosshair PROC
  cmp         ebx, dword ptr [IW4x32X64_Cell_crosshair_hit]
  jae         short taken
  jmp         qword ptr [IW4x32X64_Crosshair_Return]
taken:
  jmp         qword ptr [IW4x32X64_Crosshair_Taken]
IW4x32X64_Stub_Crosshair ENDP

; compass: lea r11d, [rcx + 18] / test r11d, r11d (corpse actor = 18 + slot; the js after it reads the test)
IW4x32X64_Stub_CorpseActor PROC
  mov         r11d, dword ptr [IW4x32X64_Cell_corpse_actor]
  add         r11d, ecx
  test        r11d, r11d
  jmp         qword ptr [IW4x32X64_CorpseActor_Return]
IW4x32X64_Stub_CorpseActor ENDP

; compass: cmp r11d, 18 / jge not-a-player (two sites, same code, same cells)
IW4x32X64_Stub_ActorPlayer1 PROC
  cmp         r11d, dword ptr [IW4x32X64_Cell_actor_player]
  jge         short taken
  jmp         qword ptr [IW4x32X64_ActorPlayer1_Return]
taken:
  jmp         qword ptr [IW4x32X64_ActorPlayer1_Taken]
IW4x32X64_Stub_ActorPlayer1 ENDP

IW4x32X64_Stub_ActorPlayer2 PROC
  cmp         r11d, dword ptr [IW4x32X64_Cell_actor_player]
  jge         short taken
  jmp         qword ptr [IW4x32X64_ActorPlayer2_Return]
taken:
  jmp         qword ptr [IW4x32X64_ActorPlayer2_Taken]
IW4x32X64_Stub_ActorPlayer2 ENDP

; compass row address: imul .., actors-per-row (26 / 136) plus the offset the compiler folded in
IW4x32X64_Stub_Stride1 PROC
  mov         rcx, rbx                 ; rcx was the destination either way; mov/imul set no flag a later
  imul        rcx, qword ptr [IW4x32X64_Cell_stride_n]   ; read consumes (the stock pair's flags die at the
  add         rcx, r10                 ; add / movsxd / and that follows it in every site)
  jmp         qword ptr [IW4x32X64_Stride1_Return]
IW4x32X64_Stub_Stride1 ENDP

IW4x32X64_Stub_Stride2 PROC
  mov         rax, r12
  imul        rax, qword ptr [IW4x32X64_Cell_stride_n]
  movsxd      r8, r11d
  jmp         qword ptr [IW4x32X64_Stride2_Return]
IW4x32X64_Stub_Stride2 ENDP

IW4x32X64_Stub_Stride3 PROC
  mov         rcx, rax
  imul        rcx, qword ptr [IW4x32X64_Cell_stride_n]
  and         r8d, 3Fh
  jmp         qword ptr [IW4x32X64_Stride3_Return]
IW4x32X64_Stub_Stride3 ENDP

; corpseinfo[entnum - 18]: subtract the clone base, then the verbatim row multiply
IW4x32X64_Stub_Corpse1 PROC
  sub         rax, qword ptr [IW4x32X64_Cell_corpse_base]
  imul        rcx, rax, 548h
  jmp         qword ptr [IW4x32X64_Corpse1_Return]
IW4x32X64_Stub_Corpse1 ENDP

; lea rax, [rcx - 18] (rcx = the movsxd'd entnum, live in no later instruction the pair leaves out): take the
; same source and subtract the cell - an entnum below the base stays the negative number the stock lea gave,
; no 32-bit wrap, and rcx rides through untouched
IW4x32X64_Stub_Corpse2 PROC
  mov         rax, rcx
  sub         rax, qword ptr [IW4x32X64_Cell_corpse_base]
  imul        rsi, rax, 548h
  jmp         qword ptr [IW4x32X64_Corpse2_Return]
IW4x32X64_Stub_Corpse2 ENDP

IW4x32X64_Stub_Corpse3 PROC
  sub         rax, qword ptr [IW4x32X64_Cell_corpse_base]
  imul        rcx, rax, 548h
  jmp         qword ptr [IW4x32X64_Corpse3_Return]
IW4x32X64_Stub_Corpse3 ENDP

IW4x32X64_Stub_Corpse4 PROC
  sub         rax, qword ptr [IW4x32X64_Cell_corpse_base]
  imul        rdi, rax, 548h
  jmp         qword ptr [IW4x32X64_Corpse4_Return]
IW4x32X64_Stub_Corpse4 ENDP

; IW4x32: CG_SetNextSnap (0x1400E98D0) notes whose body model changed in one bit per client, in 32 bits on its stack.
; A client from 64 up set a bit in the caller's saved rsi behind it, the address of the snapshot buffer: client 108
; made it 0x1000'xxxxxxxx and the game crashed. The bits live in IW4x32X64_ModelBits now. These three are called.
IW4x32X64_ModelBitsClear_Stub PROC
  mov         qword ptr [IW4x32X64_ModelBits], 0
  mov         qword ptr [IW4x32X64_ModelBits + 8], 0
  ret
IW4x32X64_ModelBitsClear_Stub ENDP

; or [bits + rdx*4], eax. r9 is free here (an argument register the call that follows does not take).
IW4x32X64_ModelBitsSet_Stub PROC
  cmp         rdx, 4
  jae         done
  lea         r9, IW4x32X64_ModelBits
  or          dword ptr [r9 + rdx * 4], eax
  cmp         rdx, 2
  jb          done
  inc         dword ptr [IW4x32X64_ModelBitsHigh]
done:
  ret
IW4x32X64_ModelBitsSet_Stub ENDP

; mov eax, [bits + r8*4]
IW4x32X64_ModelBitsGet_Stub PROC
  xor         eax, eax
  cmp         r8, 4
  jae         done
  lea         rax, IW4x32X64_ModelBits
  mov         eax, dword ptr [rax + r8 * 4]
done:
  ret
IW4x32X64_ModelBitsGet_Stub ENDP

END
