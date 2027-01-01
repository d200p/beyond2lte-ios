; SPDX-License-Identifier: MIT
; S10 port, round 179: written for this project. A function that returns a pointer into what it was handed, at a place known only when
; the shader runs and by one of two ways; called for two buffers. And whether two buffers are the same one.
; RESULT | d5c8baab d5c8baab 261809fb 261809fb 7567594b 7567594b c6b8aa9b c6b8aa9b | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS word 5 or 2 on from 3n of one buffer and of the other, added; 100 more were the two buffers the same, which they are not
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

define internal fastcc ptr addrspace(1) @there(ptr addrspace(1) %0, i64 %1) noinline {
  %3 = mul i64 %1, 3
  %4 = and i64 %1, 1
  %5 = icmp eq i64 %4, 0
  br i1 %5, label %6, label %8

6:
  %7 = add i64 %3, 5
  %a = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %7
  ret ptr addrspace(1) %a

8:
  %9 = add i64 %3, 2
  %b = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %9
  ret ptr addrspace(1) %b
}

define void @returned_pointer(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) %1, ptr addrspace(1) %2) {
  br label %loop

loop:
  %n = phi i64 [ 0, %3 ], [ %more, %loop ]
  %p = call fastcc ptr addrspace(1) @there(ptr addrspace(1) %1, i64 %n)
  %x = load i32, ptr addrspace(1) %p, align 4
  %q = call fastcc ptr addrspace(1) @there(ptr addrspace(1) %2, i64 %n)
  %next = getelementptr inbounds i32, ptr addrspace(1) %q, i64 1
  %y = load i32, ptr addrspace(1) %next, align 4
  %same = icmp eq ptr addrspace(1) %1, %2
  %more_if = select i1 %same, i32 100, i32 0
  %s = add i32 %x, %y
  %t = add i32 %s, %more_if
  %to = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %n
  store i32 %t, ptr addrspace(1) %to, align 4
  %more = add i64 %n, 1
  %end = icmp eq i64 %more, 8
  br i1 %end, label %out, label %loop

out:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @returned_pointer, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b2"}
