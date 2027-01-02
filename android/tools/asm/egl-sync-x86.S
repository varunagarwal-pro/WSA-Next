/* WSA-Next © 2027 Marek Wesołowski - wesmar
   Code patches for Microsoft's 32-bit x86 libEGL_emulation.so (WSA 2407), the same as in
   egl-sync-x64.S. ebx: the global offset table, which the calls through the PLT need too. */
    .include "patch.inc"
    .intel_syntax noprefix
    .set    got, 0x179a0
    .set    sync_lock, 0x18e88 - got    /* a pthread_mutex_t behind .bss, zero: not locked */
    .set    sync_map, 0x17998 - got     /* the address of gSyncMap */
    symbol  mutex_lock, 0x15bd0
    symbol  mutex_unlock, 0x15c20
    symbol  map_emplace, 0x16270
    symbol  map_erase, 0x162d0
    symbol  destroy_found, 0x11aed
    symbol  client_wait_found, 0x11d7a
    symbol  get_attrib_found, 0x11f3c
    symbol  dup_fence_found, 0x121ee
    symbol  wait_found, 0x1235c

/* The size in memory of .data and .bss, with the lock. */
    patch   0xc8
    .long   0x2b4                       /* was: 0x2ad */
    end_patch

/* eglCreateSyncKHR adds the new sync. eax: the key and the new pair, edx: room for the result. */
    patch   0x1150c
    mov     ebx, [esp]
    call    emplace_locked
    .org    0x11521, 0x90
    end_patch

    patch   0x1198c                     /* eglDestroySyncKHR; it takes the map from its stack later */
    mov     eax, [ebx + sync_map]
    mov     [esp + 4], eax
    mov     edx, esi
    call    find_sync
    mov     edi, eax
    mov     esi, edx
    jmp     destroy_found
    end_patch

    patch   0x11b8f                     /* and takes the sync out */
    call    erase_locked
    end_patch

    patch   0x11c0f                     /* eglClientWaitSyncKHR: the wait itself is without the lock */
    mov     [esp + 0x10], ebx
    call    find_sync
    mov     edi, eax
    mov     esi, edx
    jmp     client_wait_found
    end_patch

    patch   0x11e6d                     /* eglGetSyncAttribKHR */
    mov     [esp], ecx
    mov     ebx, ecx
    mov     edx, [ebp + 0xc]
    call    find_sync
    mov     esi, eax
    mov     edi, edx
    jmp     get_attrib_found

/* edx: the sync. Returns it in eax and its reference count, one higher, in edx; 0 and 0 when the map
   does not have it. */
find_sync:
    push    ebp
    push    esi
    push    edi
    sub     esp, 16
    mov     esi, edx
    call    lock_syncs
    xor     edx, edx
    mov     [esp], edx
    mov     [esp + 4], edx
    mov     edi, [ebx + sync_map]
    mov     ecx, [edi + 4]              /* how many buckets */
    test    ecx, ecx
    jz      2f
    imul    eax, esi, 0x5bd1e995        /* libc++'s hash of a pointer */
    mov     edx, eax
    shr     edx, 24
    xor     edx, eax
    imul    eax, edx, 0x5bd1e995
    xor     eax, 0x6f47a654
    mov     edx, eax
    shr     edx, 13
    xor     edx, eax
    imul    eax, edx, 0x5bd1e995
    mov     edx, eax
    shr     edx, 15
    xor     eax, edx
    xor     edx, edx
    div     ecx
    mov     ebp, edx                    /* its bucket */
    mov     eax, [edi]
    mov     edi, [eax + ebp*4]
    test    edi, edi
    jz      2f
1:  mov     edi, [edi]
    test    edi, edi
    jz      2f
    cmp     [edi + 8], esi
    je      3f
    mov     eax, [edi + 4]
    xor     edx, edx
    div     ecx
    cmp     edx, ebp
    je      1b
    jmp     2f
3:  mov     eax, [edi + 0xc]
    mov     edx, [edi + 0x10]
    mov     [esp], eax
    mov     [esp + 4], edx
    test    edx, edx
    jz      2f
    lock inc dword ptr [edx + 4]
2:  call    unlock_syncs
    pop     eax
    pop     edx
    add     esp, 8
    pop     edi
    pop     esi
    pop     ebp
    ret
    end_patch

    patch   0x1211d                     /* eglDupNativeFenceFDANDROID */
    mov     [esp + 0x10], eax
    mov     ebx, eax
    mov     edx, [ebp + 0xc]
    call    find_sync
    mov     esi, edx
    jmp     dup_fence_found

/* The next four are called with esp at a multiple of 16, as the functions they call expect it. */
emplace_locked:
    push    esi
    push    edi
    sub     esp, 20
    mov     esi, eax
    mov     edi, edx
    call    lock_syncs
    mov     eax, [ebx + sync_map]
    mov     [esp], edi
    mov     [esp + 4], eax
    mov     [esp + 8], esi
    mov     [esp + 12], esi
    call    map_emplace                 /* takes its first argument off the stack */
    sub     esp, 4
    call    unlock_syncs
    add     esp, 20
    pop     edi
    pop     esi
    ret

erase_locked:                           /* (map, address of the sync) */
    sub     esp, 12
    call    lock_syncs
    mov     eax, [esp + 16]
    mov     ecx, [esp + 20]
    mov     [esp], eax
    mov     [esp + 4], ecx
    call    map_erase
    call    unlock_syncs
    add     esp, 12
    ret

lock_syncs:
    lea     eax, [ebx + sync_lock]
    sub     esp, 12
    mov     [esp], eax
    call    mutex_lock
    add     esp, 12
    ret

unlock_syncs:
    lea     eax, [ebx + sync_lock]
    sub     esp, 12
    mov     [esp], eax
    call    mutex_unlock
    add     esp, 12
    ret
    end_patch

    patch   0x1225f                     /* eglWaitSyncKHR */
    mov     [esp + 0xc], ebx
    call    find_sync
    mov     edi, edx
    mov     edx, eax
    jmp     wait_found
    end_patch
