; SPDX-License-Identifier: MIT
; S10 port, round 177: written for this project. Pointers into three buffers in an array in a local, read by a number only known when
; the shader runs, and the whole array copied to another local first.
; RESULT | 413a332f 7c756e6a d9d2cbc7 766f6864 b1aaa39f ece5deda 49423b37 e6dfd8d4 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS words of the three buffers in turn
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%set = type { i32, [4 x ptr addrspace(1)] }

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

define void @local_table(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1, ptr addrspace(1) "air-buffer-no-alias" %2) {
  %a = alloca %set, align 8
  %b = alloca %set, align 8
  %a0 = getelementptr inbounds %set, ptr %a, i64 0, i32 1, i64 0
  store ptr addrspace(1) %1, ptr %a0, align 8
  %a1 = getelementptr inbounds %set, ptr %a, i64 0, i32 1, i64 1
  store ptr addrspace(1) %2, ptr %a1, align 8
  %far = getelementptr inbounds i32, ptr addrspace(1) %1, i64 40
  %a2 = getelementptr inbounds %set, ptr %a, i64 0, i32 1, i64 2
  store ptr addrspace(1) %far, ptr %a2, align 8
  %a3 = getelementptr inbounds %set, ptr %a, i64 0, i32 1, i64 3
  store ptr addrspace(1) %0, ptr %a3, align 8
  %an = getelementptr inbounds %set, ptr %a, i64 0, i32 0
  store i32 3, ptr %an, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %b, ptr align 8 %a, i64 40, i1 false)
  %bn = getelementptr inbounds %set, ptr %b, i64 0, i32 0
  br label %loop

loop:
  %n = phi i32 [ 0, %3 ], [ %more, %loop ]
  %i = zext i32 %n to i64
  %w0 = load i32, ptr addrspace(1) %1, align 4
  %s = add i32 %w0, %n
  %k = and i32 %s, 3
  %k64 = zext i32 %k to i64
  %bk = getelementptr inbounds %set, ptr %b, i64 0, i32 1, i64 %k64
  %p = load ptr addrspace(1), ptr %bk, align 8
  %q = getelementptr inbounds i32, ptr addrspace(1) %p, i64 %i
  %w = load i32, ptr addrspace(1) %q, align 4
  %m = load i32, ptr %bn, align 8
  %v = add i32 %w, %m
  %to = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %i
  store i32 %v, ptr addrspace(1) %to, align 4
  %more = add i32 %n, 1
  %end = icmp eq i32 %more, 8
  br i1 %end, label %out, label %loop

out:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @local_table, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b2"}
