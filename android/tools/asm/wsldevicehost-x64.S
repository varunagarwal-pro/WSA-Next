/* WSA-Next © 2027 Marek Wesołowski - wesmar
   Code patch for Microsoft's x64 wsldevicehost.dll (WSA 2407). ../patch-wsldevicehost.py says what
   it fixes, under the same number. */
    .include "patch.inc"
    .intel_syntax noprefix

/* 2. The cache of guest memory windows is made for no unused windows (ApertureCache::new). */
    patch   0x1ffc4
    mov     edx, 0                      /* was 0x80. The call to the constructor follows. */
    end_patch

/* 2. The first window is the big one of 64 MB, also with such a cache. */
    patch   0x21b0f
    .nops   6                           /* was je: no capacity, no big window */
    end_patch

/* 1. notify_corruption of the virtiofs devices: a closure around DebugBreak */
    patch   0x2bb40
    ret
    end_patch

/* 4. LxFile::read_dir: a position below 2 after . and .. were written, which only a negative one is */
    symbol  read_dir_error, 0xd0723     /* gives back the error in ebx, the lock and the buffer */

    patch   0xd0796
    mov     ebx, 22                     /* EINVAL. Was the assertion that ends the process. */
    jmp     read_dir_error
    end_patch

/* 3. NetConsomme's options. rcx points to them: +0x2c gateway, +0x30 the PC's address (network
   byte order), +0x3a its hardware address. */
    symbol  next_option, 0xe7e80
    symbol  bad_address, 0xe8336
    symbol  check_gateway, 0xeaac2
    symbol  own_gateway, 0xeb272

    /* gateway_ip */
    patch   0xe7c3a
    mov     [rcx + 0x2c], eax
    jmp     check_gateway               /* was jmp next_option */
    end_patch

    /* client_mac: the address is in bits 8 to 55 of rax */
    patch   0xe7ee4
    shl     rax, 8                      /* was the same with a mask in rcx, 9 bytes longer */
    shr     rax, 16
    mov     rcx, [rbp + 0x58]
    cmp     rcx, [rbp + 0x60]
    jne     bad_address
    test    rax, rax
    je      next_option                 /* zeros: the device keeps its own address */
    .nops   4
    end_patch

    /* free bytes between two functions */
    patch   0xeaac2
    cmp     eax, [rcx + 0x30]
    je      own_gateway
    jmp     next_option
    end_patch

    /* free bytes between two functions. The address is odd: .1 becomes .2, .3 also .2, .5 .6 */
    patch   0xeb272
    and     byte ptr [rcx + 0x2f], 0xfe
    or      byte ptr [rcx + 0x2f], 2
    jmp     next_option
    end_patch
