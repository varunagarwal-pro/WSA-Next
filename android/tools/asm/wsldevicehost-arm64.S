/* WSA-Next © 2027 Marek Wesołowski - wesmar
   Code patch for Microsoft's ARM64 wsldevicehost.dll (WSA 2407). ../patch-wsldevicehost.py says
   what it fixes, under the same number. */
    .include "patch.inc"

/* 2. The cache of guest memory windows is made for no unused windows (ApertureCache::new). */
    patch   0x218e4
    mov     w0, #0                      /* was 0x80. The call to the constructor follows. */
    end_patch

/* 2. The first window is the big one of 64 MB, also with such a cache. */
    patch   0x2350c
    nop                                 /* was cbz: no capacity, no big window */
    end_patch

/* 1. notify_corruption of the virtiofs devices: a closure around DebugBreak, call_mut and call */
    patch   0x2d2e0
    ret
    end_patch

    patch   0x30620
    ret
    end_patch

/* 4. LxFile::read_dir: a position below 2 after . and .. were written, which only a negative one is */
    symbol  read_dir_error, 0xd4600     /* gives back the error in w23, the lock and the buffer */

    patch   0xd46a4
    mov     w23, #22                    /* EINVAL. Was the assertion that ends the process. */
    b       read_dir_error
    end_patch

/* 3. NetConsomme's options. x9 or x10 points to them: +0x2c gateway, +0x30 the PC's address
   (network byte order), +0x3a its hardware address. */
    symbol  next_option, 0xec7e8
    symbol  own_gateway, 0x122768
    symbol  store_mac, 0x1228cc

    /* gateway_ip */
    patch   0xec628
    ldr     w10, [x9, #0x30]            /* was str w8, [x9, #0x2c] */
    b       own_gateway                 /* was b next_option */
    end_patch

    /* client_mac: the address is in x8 */
    patch   0xec84c
    cbz     x8, next_option             /* zeros: the device keeps its own address */
    ldr     x10, [sp, #0x10]
    stur    w8, [x10, #0x3a]
    b       store_mac
    end_patch

    /* free bytes between two functions. The address is odd: .1 becomes .2, .3 also .2, .5 .6 */
    patch   0x122768
    and     w11, w8, #0xfeffffff
    orr     w11, w11, #0x2000000
    cmp     w8, w10
    csel    w8, w11, w8, eq
    str     w8, [x9, #0x2c]
    b       next_option
    end_patch

    /* free bytes between two functions */
    patch   0x1228cc
    lsr     x9, x8, #32
    strh    w9, [x10, #0x3e]
    b       next_option
    end_patch
