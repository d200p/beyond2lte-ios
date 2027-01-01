; SPDX-License-Identifier: MIT
; S10 port, round 179: written for this project. Memory of the threadgroup three times over: an array of the shader's own and two buffers
; whose length only the dispatch knows, numbers 0 and 2. Each is filled whole before any is read.
; RESULT | 00000000 006ae34b 00d5c696 0140a9e1 01ab8d2c 02167077 028153c2 02ec370d | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS 3n + 1000 * 5n + 1000000 * 7n: what each of the three was given, and nothing of another
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

@own = internal addrspace(3) global [8 x i32] undef, align 4

define void @two_threadgroups(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(3) %1, ptr addrspace(3) %2) {
  br label %loop

loop:
  %n = phi i64 [ 0, %3 ], [ %more, %loop ]
  %i = trunc i64 %n to i32
  %a = mul i32 %i, 3
  %b = mul i32 %i, 5
  %c = mul i32 %i, 7
  %pa = getelementptr inbounds i32, ptr addrspace(3) %1, i64 %n
  store i32 %a, ptr addrspace(3) %pa, align 4
  %pb = getelementptr inbounds i32, ptr addrspace(3) %2, i64 %n
  store i32 %b, ptr addrspace(3) %pb, align 4
  %pc = getelementptr inbounds [8 x i32], ptr addrspace(3) @own, i64 0, i64 %n
  store i32 %c, ptr addrspace(3) %pc, align 4
  %more = add i64 %n, 1
  %end = icmp eq i64 %more, 8
  br i1 %end, label %read, label %loop

read:
  %m = phi i64 [ 0, %loop ], [ %next, %read ]
  %qa = getelementptr inbounds i32, ptr addrspace(3) %1, i64 %m
  %x = load i32, ptr addrspace(3) %qa, align 4
  %qb = getelementptr inbounds i32, ptr addrspace(3) %2, i64 %m
  %y = load i32, ptr addrspace(3) %qb, align 4
  %qc = getelementptr inbounds [8 x i32], ptr addrspace(3) @own, i64 0, i64 %m
  %z = load i32, ptr addrspace(3) %qc, align 4
  %y3 = mul i32 %y, 1000
  %z6 = mul i32 %z, 1000000
  %s = add i32 %x, %y3
  %t = add i32 %s, %z6
  %to = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %m
  store i32 %t, ptr addrspace(1) %to, align 4
  %next = add i64 %m, 1
  %done = icmp eq i64 %next, 8
  br i1 %done, label %out, label %read

out:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @two_threadgroups, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 3, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"tg0"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 3, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"tg2"}
