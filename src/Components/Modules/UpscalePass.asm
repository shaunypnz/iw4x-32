; IW4x-32: RB_SwapBuffers' swap-chain Present (0x14004FD2F..0x14004FD41) for supersampling (UpscalePass.cpp).
; The engine's bytes there: lea rcx, [rax+rax*2] / mov rcx, [rdi+rcx*8+8CC7FD8h] (the window's swap chain,
; rdi = 0x140000000) / mov rax, [rcx] / call [rax+18h] (IDirect3DSwapChain9::Present, every argument 0).
; The stub loads the same swap chain and calls UpscalePass_SwapChainPresent, which presents the downsampled
; rect or the whole frame. eax comes back as Present's HRESULT, which 0x14004FD41 tests as before. rsp is
; 16-byte aligned here (RB_SwapBuffers' frame) and its own 0x20 bytes at [rsp] are the callee's home space.

EXTERN UpscalePass_SwapChainPresent:PROC

.code

UpscalePass_PresentStub PROC
  lea         rcx, [rax+rax*2]
  mov         rcx, qword ptr [rdi+rcx*8+8CC7FD8h]
  call        UpscalePass_SwapChainPresent

  mov         rdx, 14004FD41h
  jmp         rdx
UpscalePass_PresentStub ENDP

END
