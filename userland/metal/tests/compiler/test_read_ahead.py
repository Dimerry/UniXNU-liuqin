# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Loads of constant buffers that the back end may do for threads that would not: they stay where memory is known to be."""
import ctypes as c
import mmap
import struct
import unittest

import air
import lab

PAGE, WORDS = 4096, 8
# Every way reads up to word 6. Word 7, which one reads, is beyond what is known.
BODY = '''define void @test(ptr addrspace(2) %p, ptr addrspace(1) %out, i32 %i) {
%p4 = getelementptr i32, ptr addrspace(2) %p, i64 4
%limit = load i32, ptr addrspace(2) %p4, align 4
%low = icmp slt i32 %i, %limit
br i1 %low, label %below, label %above
below:
%a = load i32, ptr addrspace(2) %p, align 4
%p6 = getelementptr i32, ptr addrspace(2) %p, i64 6
%b = load i32, ptr addrspace(2) %p6, align 4
%x = add i32 %a, %b
br label %done
above:
%p1 = getelementptr i32, ptr addrspace(2) %p, i64 1
%d = load i32, ptr addrspace(2) %p1, align 4
%p7 = getelementptr i32, ptr addrspace(2) %p, i64 7
%e = load i32, ptr addrspace(2) %p7, align 4
%y = sub i32 %d, %e
br label %done
done:
%r = phi i32 [ %x, %below ], [ %y, %above ]
%o = getelementptr i32, ptr addrspace(1) %out, i32 %i
store i32 %r, ptr addrspace(1) %o
ret void
}
!air.kernel = !{!0}
!0 = !{ptr @test, !{}, !{!1, !2, !3}}
!1 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read"}
!2 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write"}
!3 = !{i32 2, !"air.thread_position_in_grid"}
'''
VALUES = [3, 50, 700, 9000, 0, 0, 20, 8]


class ReadAhead(unittest.TestCase):
    def setUp(self):
        self.pages = mmap.mmap(-1, 2 * PAGE)
        self.address = c.addressof(c.c_char.from_buffer(self.pages))
        self.protect = c.CDLL(None, use_errno=True).mprotect
        self.protect.argtypes = [c.c_void_p, c.c_size_t, c.c_int]
        self.nir, self.header = lab.compile(air.assemble(BODY), lab.COMPUTE)

    def run_at(self, at, limit, words=WORDS):
        """The results of eight threads, of which those below LIMIT go one way, with the parameters AT that place of two pages."""
        values = list(VALUES)
        values[4] = limit
        c.memmove(self.address + at, struct.pack(f'<{words}i', *values[:words]), 4 * words)
        out = lab.Buffer(bytes(32))
        lab.dispatch(self.nir, self.header, lab.record(self.header, lab.Heap(), {0: self.address + at, 1: out.address}, grid=(8, 1, 1)), (8, 1, 1), (1, 1, 1))
        return struct.unpack('<8i', out.bytes())

    def test_each_way_reads_its_own(self):
        for at in (0, 256, PAGE - 4 * WORDS, PAGE - 28, PAGE - 16, PAGE - 4, PAGE):      # across the pages at each word, and not
            for limit in (0, 3, 8):
                with self.subTest(at=at, limit=limit):
                    self.assertEqual(tuple(23 if i < limit else 42 for i in range(8)), self.run_at(at, limit))

    def test_nothing_is_read_from_a_page_that_no_thread_reads(self):
        self.assertEqual(0, self.protect(self.address + PAGE, PAGE, 0))
        try:
            self.assertEqual((23,) * 8, self.run_at(PAGE - 28, 8, words=7))
        finally:
            self.protect(self.address + PAGE, PAGE, mmap.PROT_READ | mmap.PROT_WRITE)
