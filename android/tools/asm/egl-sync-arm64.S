/* WSA-Next © 2027 Marek Wesołowski - wesmar
   Code patches for Microsoft's ARM64 libEGL_emulation.so (WSA 2407), the same as in
   egl-sync-x64.S. */
    .include "patch.inc"
    symbol  sync_lock, 0x194b8          /* a pthread_mutex_t behind .bss, zero: not locked */
    symbol  sync_map, 0x17ac0           /* the address of gSyncMap */
    symbol  mutex_lock, 0x161d0
    symbol  mutex_unlock, 0x16220
    symbol  atomic_add, 0x16030         /* x0: how much, x1: where */
    symbol  map_emplace, 0x16860
    symbol  map_erase, 0x11b30
    symbol  destroy_found, 0x11a64
    symbol  client_wait_found, 0x11e68
    symbol  get_attrib_found, 0x12040
    symbol  dup_fence_found, 0x122b0
    symbol  wait_found, 0x12454

/* The size in memory of .data and .bss, with the lock. */
    patch   0x148
    .quad   0x598                       /* was: 0x56d */
    end_patch

/* eglCreateSyncKHR adds the new sync. */
    patch   0x11510
    bl      emplace_locked
    end_patch

/* The functions below look for their sync, in x1, and go on with what find_sync gives them. All of
   them already treat "no sync and no count" as not found. */
    patch   0x118f8                     /* eglDestroySyncKHR */
    bl      find_sync
    mov     x20, x0
    mov     x19, x1
    b       destroy_found
    end_patch

    patch   0x11ad0                     /* and takes it out */
    bl      erase_locked
    end_patch

    patch   0x11cd8                     /* eglClientWaitSyncKHR: the wait itself is without the lock */
    mov     x19, x3
    mov     w20, w2
    bl      find_sync
    mov     x23, x0
    mov     x22, x1
    b       client_wait_found
    end_patch

    patch   0x11f24                     /* eglGetSyncAttribKHR */
    mov     x19, x3
    mov     w21, w2
    bl      find_sync
    mov     x22, x0
    mov     x20, x1
    b       get_attrib_found

/* x1: the sync. Returns it in x0 and its reference count, one higher, in x1; 0 and 0 when the map
   does not have it. */
find_sync:
    stp     x29, x30, [sp, #-0x30]!
    mov     x29, sp
    stp     x19, x20, [sp, #0x10]
    str     x21, [sp, #0x20]
    mov     x19, x1
    adr     x0, sync_lock
    bl      mutex_lock
    mov     x20, xzr
    mov     x21, xzr
    ldr     x8, sync_map
    ldp     x9, x10, [x8]               /* the buckets and how many */
    cbz     x10, 2f
    mov     x11, #0x2d69                /* libc++'s hash of a pointer */
    movk    x11, #0xeb38, lsl #16
    movk    x11, #0xea08, lsl #32
    movk    x11, #0x9ddf, lsl #48
    lsr     x12, x19, #32
    lsl     w13, w19, #3
    add     x13, x13, #8
    eor     x13, x13, x12
    mul     x13, x13, x11
    eor     x12, x13, x12
    eor     x12, x12, x13, lsr #47
    mul     x12, x12, x11
    eor     x12, x12, x12, lsr #47
    mul     x12, x12, x11
    udiv    x13, x12, x10
    msub    x12, x13, x10, x12          /* its bucket */
    ldr     x8, [x9, x12, lsl #3]
    cbz     x8, 2f
1:  ldr     x8, [x8]
    cbz     x8, 2f
    ldp     x9, x11, [x8, #8]
    cmp     x11, x19
    b.eq    3f
    udiv    x13, x9, x10
    msub    x9, x13, x10, x9
    cmp     x9, x12
    b.eq    1b
    b       2f
3:  ldp     x20, x21, [x8, #0x18]
    cbz     x21, 2f
    mov     x0, #1
    add     x1, x21, #8
    bl      atomic_add
2:  adr     x0, sync_lock
    bl      mutex_unlock
    mov     x0, x20
    mov     x1, x21
    ldr     x21, [sp, #0x20]
    ldp     x19, x20, [sp, #0x10]
    ldp     x29, x30, [sp], #0x30
    ret
    end_patch

    patch   0x1219c                     /* eglDupNativeFenceFDANDROID */
    bl      find_sync
    mov     x19, x0
    mov     x20, x1
    b       dup_fence_found

emplace_locked:
    adr     x8, map_emplace
    b       1f
erase_locked:
    adr     x8, map_erase
1:  stp     x29, x30, [sp, #-0x30]!     /* calls x8(x0, x1, x2) with the lock held */
    mov     x29, sp
    stp     x19, x20, [sp, #0x10]
    stp     x21, x22, [sp, #0x20]
    mov     x19, x8
    mov     x20, x0
    mov     x21, x1
    mov     x22, x2
    adr     x0, sync_lock
    bl      mutex_lock
    mov     x0, x20
    mov     x1, x21
    mov     x2, x22
    blr     x19
    adr     x0, sync_lock
    bl      mutex_unlock
    ldp     x21, x22, [sp, #0x20]
    ldp     x19, x20, [sp, #0x10]
    ldp     x29, x30, [sp], #0x30
    ret
    end_patch

    patch   0x12318                     /* eglWaitSyncKHR */
    mov     w20, w2
    bl      find_sync
    mov     x21, x0
    mov     x19, x1
    b       wait_found
    end_patch
