EXTERN QuickPatch_SetAspectRatio:PROC
EXTERN QuickPatch_SetAutoAspectRatio:PROC
EXTERN QuickPatch_CL_KeyEvent_OnEscape:PROC

; IW4x-32: these stubs index the cgame's clientinfo[], which still has the stock 18 rows (Game::STOCK_CLIENTS).
IW4X32_CG_CLIENTS equ 18

.data

QuickPatch_SetAspectRatio_Return            DQ 140031F42h
QuickPatch_CL_KeyEvent_ConsoleEscape_Return DQ 1400EEADDh

.code

QuickPatch_SetAspectRatio_Stub PROC FRAME
  cmp         edx, 1
  je          wide

  cmp         edx, 2
  je          custom

  mov         rax, 140031E96h
  jmp         rax

wide:
  mov         rax, 140031F1Ch
  jmp         rax

custom:
  push        qword ptr [QuickPatch_SetAspectRatio_Return]
  sub         rsp, 28h
 .allocstack  28h
 .endprolog

  call        QuickPatch_SetAspectRatio
  add         rsp, 30h

  mov         dl, 1

  mov         rax, 140031F42h
  jmp         rax
QuickPatch_SetAspectRatio_Stub ENDP

; Both aspect stubs sit inside R_SetWindowParms()'s ratio chain and owe it the
; same answer: the ratio in vidConfig's aspectRatioWindow, and wideScreen in dl
; for the Dvar_SetBool() the tail at 0x140031F42 calls. They take eax / edx in,
; touch nothing but the shadow space they return through, and leave every other
; register and flag alone - the chain still reads what it left in them.
;
; Here eax is auto's n = round(16 * height / width), which stock compares to 10.
; Every route leaves by a fixed address: below 9 goes to
; QuickPatch::SetAutoAspectRatio, 10 to stock's 16:10, above 10 to its 4:3, and
; 9 (= 16:9, 1366x768 gives 8.996) to its 16:9. Nothing runs the hooked bytes
; again, so the short jne in them - and a trampoline that would have to move it
; somewhere else - is never reached.
QuickPatch_SetAutoAspectRatio_Stub PROC FRAME
  cmp         eax, 9
  jl          wider

  cmp         eax, 10
  je          wide_16_10
  jg          standard

  mov         rax, 140031F1Ch
  jmp         rax

wide_16_10:
  mov         rax, 140031F06h
  jmp         rax

standard:
  mov         rax, 140031F30h
  jmp         rax

wider:
  push        qword ptr [QuickPatch_SetAspectRatio_Return]
  sub         rsp, 28h
 .allocstack  28h
 .endprolog

  call        QuickPatch_SetAutoAspectRatio
  add         rsp, 30h

  mov         dl, al

  mov         rax, 140031F42h
  jmp         rax
QuickPatch_SetAutoAspectRatio_Stub ENDP

QuickPatch_CL_KeyEvent_ConsoleEscape_Stub PROC FRAME
  test        dl, 1
  jz          no_console

  push        qword ptr [QuickPatch_CL_KeyEvent_ConsoleEscape_Return]
  sub         rsp, 28h
 .allocstack  28h
 .endprolog

  call        QuickPatch_CL_KeyEvent_OnEscape
  add         rsp, 30h

  mov         rax, 1400EEADDh
  jmp         rax

no_console:
  test        dl, 10h
  jnz         ui

  mov         rax, 1400EE962h
  jmp         rax

ui:
  mov         rax, 1400EE9C4h
  jmp         rax
QuickPatch_CL_KeyEvent_ConsoleEscape_Stub ENDP

QuickPatch_VehicleFx_PlayerIndexCheck_Stub PROC
  cmp         eax, IW4X32_CG_CLIENTS
  jb          valid

  test        r9d, r9d
  ret

valid:
  imul        rdx, rax, 548h
  cmp         r9d, [rdx+r13+109B4Ch]
  ret
QuickPatch_VehicleFx_PlayerIndexCheck_Stub ENDP

QuickPatch_VehicleCl_SetPlayerIndex_UpdateEntity_Stub PROC
  mov         eax, [rdx+158h]
  cmp         eax, IW4X32_CG_CLIENTS
  jb          valid
  xor         eax, eax

valid:
  mov         [rbx+r12+6742308h], eax
  ret
QuickPatch_VehicleCl_SetPlayerIndex_UpdateEntity_Stub ENDP

QuickPatch_VehicleCl_SetPlayerIndex_ResetEntity_Stub PROC
  mov         eax, [rbp+158h]
  cmp         eax, IW4X32_CG_CLIENTS
  jb          valid
  xor         eax, eax

valid:
  mov         [rsi+38h], eax
  ret
QuickPatch_VehicleCl_SetPlayerIndex_ResetEntity_Stub ENDP

END
