option casemap:none

EXTERN ScriptPatches_RemoveRefToObject_Bad:PROC
EXTERN ScriptPatches_MT_AllocIndex_Failed:PROC
EXTERN ScriptPatches_ObjectIds:DWORD

.code

ScriptPatches_RemoveRefToObject_Stub PROC FRAME
  cmp         ecx, ScriptPatches_ObjectIds
  jae         bad

  mov         [rsp+8h], rbx

  mov         rax, 1402233A5h
  jmp         rax

bad:
  mov         rdx, [rsp]
  sub         rsp, 28h
 .allocstack  28h
 .endprolog

  call        ScriptPatches_RemoveRefToObject_Bad
  add         rsp, 28h
  ret
ScriptPatches_RemoveRefToObject_Stub ENDP

ScriptPatches_MT_AllocIndex_Stub PROC
  mov         ecx, r13d
  jmp         ScriptPatches_MT_AllocIndex_Failed
ScriptPatches_MT_AllocIndex_Stub ENDP

; IW4x-32: the game's MT_Free() from its first byte: the instructions that our jump replaced, then the rest of it.
ScriptPool_GameFree PROC
  mov         qword ptr [rsp+8], rbx
  push        rdi
  sub         rsp, 20h
  mov         r8d, edx
  mov         rax, 14021CC3Dh
  jmp         rax
ScriptPool_GameFree ENDP

END
