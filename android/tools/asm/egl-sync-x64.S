/* WSA-Next © 2027 Marek Wesołowski - wesmar
   Code patches for Microsoft's 64-bit x86 libEGL_emulation.so (WSA 2407). ../patch-libegl.py says
   what they fix. The new code takes the place of the searches it replaces. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  sync_lock, 0x1c538          /* a pthread_mutex_t behind .bss, zero: not locked */
    symbol  sync_map, 0x1ab50           /* the address of gSyncMap */
    symbol  mutex_lock, 0x188a0
    symbol  mutex_unlock, 0x188f0
    symbol  map_emplace, 0x18f30
    symbol  map_erase, 0x14ab0
    symbol  destroy_found, 0x149ed
    symbol  client_wait_found, 0x14e1d
    symbol  get_attrib_found, 0x1500d
    symbol  dup_fence_found, 0x152ba
    symbol  wait_found, 0x1547d

/* The size in memory of .data and .bss, with the lock. */
    patch   0x148
    .quad   0x5a0                       /* was: 0x571 */
    end_patch

/* eglCreateSyncKHR adds the new sync. */
    patch   0x14475
    call    emplace_locked
    end_patch

/* The functions below look for their sync, in rsi, and go on with what find_sync gives them. All of
   them already treat "no sync and no count" as not found. */
    patch   0x14842                     /* eglDestroySyncKHR */
    mov     r15d, 1
    call    find_sync
    mov     rbp, rax
    mov     r14, rdx
    jmp     destroy_found
    end_patch

    patch   0x14a5b                     /* and takes it out */
    call    erase_locked
    end_patch

    patch   0x14c70                     /* eglClientWaitSyncKHR: the wait itself is without the lock */
    mov     r14, rcx
    mov     r13d, edx
    call    find_sync
    mov     rbx, rax
    mov     r15, rdx
    jmp     client_wait_found
    end_patch

    patch   0x14ed8                     /* eglGetSyncAttribKHR */
    mov     r14, rcx
    mov     r12d, edx
    call    find_sync
    mov     rbx, rax
    mov     r15, rdx
    mov     r8d, r12d
    jmp     get_attrib_found

/* rsi: the sync. Returns it in rax and its reference count, one higher, in rdx; 0 and 0 when the map
   does not have it. */
find_sync:
    push    rbx
    push    rbp
    push    r12
    mov     rbx, rsi
    lea     rdi, [rip + sync_lock]
    call    mutex_lock
    xor     ebp, ebp
    xor     r12d, r12d
    mov     r8, [rip + sync_map]
    mov     rdi, [r8 + 8]               /* how many buckets */
    test    rdi, rdi
    jz      2f
    mov     rcx, rbx                    /* libc++'s hash of a pointer */
    shr     rcx, 32
    lea     eax, [rbx*8]
    add     rax, 8
    xor     rax, rcx
    movabs  rsi, 0x9ddfea08eb382d69
    imul    rax, rsi
    xor     rcx, rax
    shr     rax, 47
    xor     rax, rcx
    imul    rax, rsi
    mov     rcx, rax
    shr     rcx, 47
    xor     rax, rcx
    imul    rax, rsi
    xor     edx, edx
    div     rdi
    mov     r9, rdx                     /* its bucket */
    mov     rcx, [r8]
    mov     rcx, [rcx + r9*8]
    test    rcx, rcx
    jz      2f
1:  mov     rcx, [rcx]
    test    rcx, rcx
    jz      2f
    cmp     [rcx + 0x10], rbx
    je      3f
    mov     rax, [rcx + 8]
    xor     edx, edx
    div     rdi
    cmp     rdx, r9
    je      1b
    jmp     2f
3:  mov     rbp, [rcx + 0x18]
    mov     r12, [rcx + 0x20]
    test    r12, r12
    jz      2f
    lock inc qword ptr [r12 + 8]
2:  lea     rdi, [rip + sync_lock]
    call    mutex_unlock
    mov     rax, rbp
    mov     rdx, r12
    pop     r12
    pop     rbp
    pop     rbx
    ret
    end_patch

    patch   0x15197                     /* eglDupNativeFenceFDANDROID */
    call    find_sync
    mov     r14, rdx
    jmp     dup_fence_found

emplace_locked:
    lea     rax, [rip + map_emplace]
    jmp     1f
erase_locked:
    lea     rax, [rip + map_erase]
1:  push    rbx                         /* calls rax(rdi, rsi, rdx) with the lock held */
    push    rbp
    push    r12
    push    r13
    push    r14
    mov     rbx, rax
    mov     rbp, rdi
    mov     r12, rsi
    mov     r13, rdx
    lea     rdi, [rip + sync_lock]
    call    mutex_lock
    mov     rdi, rbp
    mov     rsi, r12
    mov     rdx, r13
    call    rbx
    lea     rdi, [rip + sync_lock]
    call    mutex_unlock
    pop     r14
    pop     r13
    pop     r12
    pop     rbp
    pop     rbx
    ret
    end_patch

    patch   0x15320                     /* eglWaitSyncKHR */
    mov     r13d, edx
    call    find_sync
    mov     rbx, rax
    mov     r14, rdx
    mov     r8d, r13d
    jmp     wait_found
    end_patch
