#!/usr/bin/env python3
"""
Put a bare-metal program in front of Android's kernel in a boot image (header v2 or v4).

  chainboot.py <android-boot.img> <program.bin> <out.img> [payload.bin]

LK decompresses the kernel to 0x40080000 and enters it there. The new kernel is gzip of:
program.bin, padded to CHAIN_OFFSET, then Android's own (uncompressed) Image. The program runs
first and then moves the Image down to 0x40080000 and starts it (mtkloader/fbdiag.c). An optional
payload (mtkloader's "XNUP") follows the Image, 16-aligned. The program's own arm64 header gets
the Image's length in res2 (0x28), the payload's offset in res3 (0x30) and a covering image_size.
Everything else - header fields, cmdline, ramdisk, dtb - is copied from the Android image.
"""
import gzip
import hashlib
import struct
import sys

CHAIN_OFFSET = 0x40000
BOOT_PARTITION = 32 << 20


def pad(b, n):
    return b + b'\0' * (-len(b) % n)


def main():
    src, prog_path, out = sys.argv[1:4]
    payload = open(sys.argv[4], 'rb').read() if len(sys.argv) > 4 else b''
    d = open(src, 'rb').read()
    assert d[:8] == b'ANDROID!', 'not an Android boot image'
    page, hver = struct.unpack_from('<II', d, 36)
    if hver == 2:
        ksize, _, rsize, _, ssize, _, _, page, hver = struct.unpack_from('<9I', d, 8)
        rdo_size = struct.unpack_from('<I', d, 1632)[0]
        dtb_size = struct.unpack_from('<I', d, 1648)[0]
        parts_in_order = True
    elif hver == 4:
        # Android header v4: the page size is always 4096, and this phone's image has no
        # ramdisk, second stage, recovery dtb or DT blob in boot.img (all sizes are zero).
        ksize = struct.unpack_from('<I', d, 8)[0]
        page = 4096
        rsize = ssize = rdo_size = dtb_size = 0
        parts_in_order = False
    else:
        raise SystemExit(f'{src}: header v{hver}, expected 2 or 4')

    def pages(n):
        return (n + page - 1) // page * page

    off = page
    kernel = d[off:off + ksize]; off += pages(ksize)
    ramdisk = d[off:off + rsize]; off += pages(rsize)
    second = d[off:off + ssize]; off += pages(ssize)
    rdo = d[off:off + rdo_size]; off += pages(rdo_size)
    dtb = d[off:off + dtb_size]

    image = gzip.decompress(kernel) if kernel[:2] == b'\x1f\x8b' else kernel
    assert image[0x38:0x3c] == b'ARM\x64', 'Android kernel is not an arm64 Image'
    # A HakiOS chainboot image is itself a program header in front of Android's Image: its
    # header has the Image length at 0x28 and the payload offset at 0x30, and starts with a
    # branch to its own entry. Chaining one of these would wrap the loader inside itself.
    res3, res4 = struct.unpack_from('<QQ', image, 0x28)
    code0 = struct.unpack_from('<I', image, 0)[0]
    if res3 or res4 or (code0 & 0xfc000000) == 0x14000000:
        raise SystemExit(f'{src}: the kernel Image is itself a HakiOS chainboot/loader image '
                         f'(code0={code0:#010x}, res3={res3:#x}, res4={res4:#x}), not a plain '
                         f'Android kernel Image: pass the phone\'s plain rooted boot image, '
                         f'not an image already built by chainboot.py')
    linux_image_size = struct.unpack_from('<Q', image, 0x10)[0]

    prog = bytearray(open(prog_path, 'rb').read())
    assert prog[0x38:0x3c] == b'ARM\x64', 'program has no arm64 header'
    assert len(prog) <= CHAIN_OFFSET, 'program too large'
    payload_off = CHAIN_OFFSET + len(pad(image, 16)) if payload else 0
    total = max(CHAIN_OFFSET + linux_image_size, payload_off + len(payload))
    struct.pack_into('<Q', prog, 0x10, (total + 0xfffff) & ~0xfffff)
    struct.pack_into('<Q', prog, 0x28, len(image))
    struct.pack_into('<Q', prog, 0x30, payload_off)
    blob = bytes(prog) + b'\0' * (CHAIN_OFFSET - len(prog)) + image
    if payload:
        blob = pad(blob, 16) + payload
    new_kernel = gzip.compress(blob, 9, mtime=0)

    hdr = bytearray(d[:page])
    struct.pack_into('<I', hdr, 8, len(new_kernel))
    if parts_in_order:
        # v2's checksum field. A v4 header leaves this area zero on this phone; keep it that way.
        sha = hashlib.sha1()
        for part in (new_kernel, ramdisk, second, rdo, dtb):
            sha.update(part)
            sha.update(struct.pack('<I', len(part)))
        hdr[576:608] = pad(sha.digest(), 32)

    img = bytes(hdr) + pad(new_kernel, page) + pad(ramdisk, page) + pad(second, page) + pad(rdo, page) + pad(dtb, page)
    # The source image's size is the size of this phone's boot partition (32 MB on the first
    # phone, 64 MB here): an image any larger is refused by fastboot.
    limit = len(d)
    if len(img) > limit:
        raise SystemExit(f'{out}: {len(img)} bytes, more than the {limit} of the boot partition '
                         f'({len(img) - limit} too many): the payload has to shrink')
    open(out, 'wb').write(img)
    print(f'{out}: {len(img)} bytes (program {len(prog)}, Image {len(image)}, payload {len(payload)}, kernel gz {len(new_kernel)})')


if __name__ == '__main__':
    main()
