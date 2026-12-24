option casemap:none

; IW4x-32: the stubs behind the hooks of src/Game/IW4x32X64Engine.hpp (HOOKS). Each one replaces exactly the
; instructions its row pins and jumps back through a qword, so no register the game reads afterwards changes.

EXTERN IW4x32X64_NeedSnapshot:BYTE
EXTERN IW4x32X64_LayoutClients:DWORD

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

; SV_SendClientMessages: needsSnapshot[18] lives on the stack at [rsp+28h]. It becomes a global of 32.
;   lea rcx, [rsp+28h]  (r8d = 18 already)  ->  memset(IW4x32X64_NeedSnapshot, 0, 32)
IW4x32X64_NeedSnapshotClear_Stub PROC
  lea         rcx, [IW4x32X64_NeedSnapshot]
  mov         r8d, 32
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

END
