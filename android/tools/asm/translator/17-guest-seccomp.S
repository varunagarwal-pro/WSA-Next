/* WSA-Next © 2027 Marek Wesołowski - wesmar
   Patch 17: a seccomp filter of ARM64 code is refused instead of ending the app (#338).
   berberis::PrctlForGuest in libndk_translation.so, x86_64-36_r07.

   For prctl(PR_SET_SECCOMP) the translator walks through the app's BPF filter and replaces the
   constant of every jump with the x86-64 number of that ARM64 system call, in the app's own memory.
   It takes each constant for a system call number, also the one a filter compares the architecture
   with (AUDIT_ARCH_AARCH64). That one has no x86-64 number, and the translator aborts the app with
   "Unsupported guest syscall number in PR_SET_SECCOMP". A null filter, the usual question whether
   the kernel knows filters, was read without a check and ended in SIGSEGV.

   Such a filter cannot work here anyway: the kernel sees x86-64 calls, the translator's own among
   them. So frameworks/base 0004 lets the kernel answer ENOSYS to apps that run translated code, and
   PrctlForGuest now gives the same answer before it touches the filter. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  errno_plt, 0x45cf80         /* __errno@plt */
    .set    ENOSYS, 38

    patch   0x4443c7                    /* option is PR_SET_SECCOMP, was: the walk through the filter */
    call    errno_plt
    mov     dword ptr [rax], ENOSYS
    mov     eax, -1
    add     rsp, 0x18
    pop     rbx
    pop     r12
    pop     r13
    pop     r14
    pop     r15
    pop     rbp
    ret
    end_patch
